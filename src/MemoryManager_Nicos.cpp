// Nicos - MO2: emulated RAM, frames and per-process virtual memory.
// Demand paging, backing store and paging counters added by Kyla (see MO2-HANDOFF.md).
#include "MemoryManager_Nicos.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace csopesy {
namespace {
constexpr std::uint64_t HeaderLines = 5;
constexpr std::size_t LineWidth = 64;

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
} 

MemoryManager::MemoryManager(const Config& config, std::string backingStorePath)
    : frameSize_(config.memPerFrame),
      frameCount_(config.maxOverallMem / config.memPerFrame),
      backingStorePath_(std::move(backingStorePath)),
      frames_(config.maxOverallMem / config.memPerFrame, false),
      ram_(static_cast<std::size_t>(config.maxOverallMem / config.memPerFrame * config.memPerFrame), 0),
      frameOwner_(config.maxOverallMem / config.memPerFrame) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto path = backingStorePath_.empty() ? std::string(DefaultBackingStorePath) : backingStorePath_;
    store_.open(path, std::ios::in | std::ios::out | std::ios::trunc | std::ios::binary);
    if (!store_.is_open()) throw std::runtime_error("Cannot open backing store '" + path + "'.");
    writeHeaderLocked();
    store_.flush();
}

MemoryManager::~MemoryManager() { flushBackingStore(); }

void MemoryManager::flushBackingStoreIfDue() { flushBackingStore(); }

void MemoryManager::flushBackingStore() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (store_.is_open()) store_.flush();
}

std::uint64_t MemoryManager::framesInUse() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<std::uint64_t>(std::count(frames_.begin(), frames_.end(), true));
}

void MemoryManager::allocateProcess(ProcessId pid, std::uint64_t memorySize) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (processes_.count(pid)) throw ProcessError("Process already has an address space.");
    ProcessMemory memory;
    memory.size = memorySize;
    // Round up so a process smaller than one frame (e.g. 64 B with 256 B frames)
    // still gets one page; a non-empty address space always has at least one page.
    const std::uint64_t pageCount =
        memorySize == 0 ? 0 : std::max<std::uint64_t>(1, (memorySize + frameSize_ - 1) / frameSize_);
    memory.pageTable.assign(pageCount, PageTableEntry{});
    processes_.emplace(pid, std::move(memory));
}

void MemoryManager::freeProcess(ProcessId pid) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end()) return;
    for (std::uint64_t page = 0; page < found->second.pageTable.size(); ++page) {
        const auto& entry = found->second.pageTable[page];
        if (entry.resident && entry.frame < frames_.size()) releaseFrameLocked(entry.frame);
        pinned_.erase({pid, page});
    }
    std::vector<PageKey> stored;
    for (const auto& entry : storeSlots_) {
        if (entry.first.first == pid) stored.push_back(entry.first);
    }
    for (const auto& key : stored) {
        try { dropPageLocked(key); } catch (...) { storeSlots_.erase(key); }
    }
    processes_.erase(found);
}

bool MemoryManager::isAllocated(ProcessId pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return processes_.count(pid) != 0;
}

ProcessMemory MemoryManager::processMemory(ProcessId pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    return found == processes_.end() ? ProcessMemory{} : found->second;
}

std::vector<std::uint64_t> MemoryManager::pagesFor(std::uint64_t address) const {
    const auto first = address / frameSize_;
    const auto last = (address + 1) / frameSize_;
    if (first == last) return {first};
    return {first, last};
}

std::vector<std::uint64_t> MemoryManager::symbolTablePages(ProcessId pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || found->second.size == 0) return {};
    const auto tableEnd = std::min<std::uint64_t>(SymbolTableSize, found->second.size);
    std::vector<std::uint64_t> pages;
    for (std::uint64_t page = 0; page * frameSize_ < tableEnd; ++page) pages.push_back(page);
    return pages;
}

std::uint64_t MemoryManager::ensureResident(
    ProcessId pid,
    const std::vector<std::uint64_t>& pages
) {
    std::lock_guard<std::mutex> lock(mutex_);

    const auto found = processes_.find(pid);
    if (found == processes_.end() || frameCount_ == 0) {
        return 0;
    }

    auto& table = found->second.pageTable;

    // A process larger than physical RAM cannot become fully resident.
    // Keep it waiting instead of allowing partial paging to let it execute.
    if (table.size() > frameCount_) {
        return 1;
    }

    std::set<std::uint64_t> wanted;

    for (const auto page : pages) {
        if (page < table.size()) {
            wanted.insert(page);
        }
    }

    std::uint64_t faults = 0;

    for (const auto page : wanted) {
        if (table[page].resident) {
            continue;
        }

        ++faults;
        ++pageFaults_;

        const auto frame = takeFrameLocked(wanted, pid);
        const PageKey key{pid, page};
        auto* destination = ram_.data() + frame * frameSize_;

        if (loadPageLocked(key, destination)) {
            dropPageLocked(key);
        } else {
            std::fill(
                destination,
                destination + frameSize_,
                std::uint8_t{0}
            );
        }

        frames_[frame] = true;
        frameOwner_[frame] = key;
        fifo_.push_back(frame);
        table[page] = PageTableEntry{true, frame};

        ++pagedIn_;
        pinned_.insert(key);
    }

    if (faults == 0) {
        for (const auto page : wanted) {
            pinned_.erase({pid, page});
        }
    }

    return faults;
}

std::uint64_t MemoryManager::takeFrameLocked(const std::set<std::uint64_t>& keepPages, ProcessId pid) {
    for (std::uint64_t frame = 0; frame < frameCount_; ++frame) {
        if (!frames_[frame]) return frame;
    }
    // FIFO replacement. First pass skips pages another process faulted in but has
    // not used yet, so two processes cannot keep evicting each other's pages.
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto frame : fifo_) {
            const auto& owner = frameOwner_[frame];
            if (owner.first == pid && keepPages.count(owner.second)) continue;
            if (pass == 0 && pinned_.count(owner)) continue;
            evictLocked(frame);
            return frame;
        }
    }
    throw std::logic_error("No frame can be evicted.");
}

void MemoryManager::evictLocked(std::uint64_t frame) {
    const auto key = frameOwner_[frame];
    const auto* source = ram_.data() + frame * frameSize_;
    storePageLocked(key, source);
    ++pagedOut_;
    const auto process = processes_.find(key.first);
    if (process != processes_.end() && key.second < process->second.pageTable.size()) {
        process->second.pageTable[key.second].resident = false;
    }
    pinned_.erase(key);
    releaseFrameLocked(frame);
}

void MemoryManager::releaseFrameLocked(std::uint64_t frame) {
    frames_[frame] = false;
    const auto position = std::find(fifo_.begin(), fifo_.end(), frame);
    if (position != fifo_.end()) fifo_.erase(position);
}

std::uint8_t MemoryManager::readByteLocked(ProcessId pid, std::uint64_t address) {
    const auto page = address / frameSize_;
    const auto& entry = processes_.at(pid).pageTable.at(page);
    if (entry.resident) return ram_[entry.frame * frameSize_ + address % frameSize_];
    std::vector<std::uint8_t> bytes(frameSize_, 0);  
    loadPageLocked({pid, page}, bytes.data());
    return bytes[address % frameSize_];
}

void MemoryManager::writeByteLocked(ProcessId pid, std::uint64_t address, std::uint8_t value) {
    const auto page = address / frameSize_;
    const auto& entry = processes_.at(pid).pageTable.at(page);
    if (entry.resident) {
        ram_[entry.frame * frameSize_ + address % frameSize_] = value;
        return;
    }
    std::vector<std::uint8_t> bytes(frameSize_, 0);
    loadPageLocked({pid, page}, bytes.data());
    bytes[address % frameSize_] = value;
    storePageLocked({pid, page}, bytes.data());
}

std::uint16_t MemoryManager::read(ProcessId pid, std::uint64_t address) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || found->second.size < 2 || address > found->second.size - 2) {
        throw MemoryAccessViolationError(pid, address);
    }
    const std::uint16_t low = readByteLocked(pid, address);
    const std::uint16_t high = readByteLocked(pid, address + 1);
    return static_cast<std::uint16_t>(low | (high << 8));
}

void MemoryManager::write(ProcessId pid, std::uint64_t address, std::uint16_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || found->second.size < 2 || address > found->second.size - 2) {
        throw MemoryAccessViolationError(pid, address);
    }
    writeByteLocked(pid, address, static_cast<std::uint8_t>(value & 0xff));
    writeByteLocked(pid, address + 1, static_cast<std::uint8_t>(value >> 8));
}

void MemoryManager::writeSymbol(ProcessId pid, std::uint64_t slot, std::uint16_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    const auto address = slot * 2;
    if (found == processes_.end() || slot >= MaxVariables || address + 1 >= found->second.size) return;
    writeByteLocked(pid, address, static_cast<std::uint8_t>(value & 0xff));
    writeByteLocked(pid, address + 1, static_cast<std::uint8_t>(value >> 8));
}

MemoryStats MemoryManager::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    MemoryStats result;
    result.frameSize = frameSize_;
    result.frameCount = frameCount_;
    result.framesInUse = static_cast<std::uint64_t>(std::count(frames_.begin(), frames_.end(), true));
    result.pagedIn = pagedIn_;
    result.pagedOut = pagedOut_;
    result.pageFaults = pageFaults_;
    for (const auto& entry : processes_) {
        ProcessMemoryStats line;
        line.pid = entry.first;
        line.size = entry.second.size;
        line.pageCount = entry.second.pageTable.size();
        for (const auto& page : entry.second.pageTable) line.residentPages += page.resident ? 1 : 0;
        result.processes.push_back(line);
    }
    std::sort(result.processes.begin(), result.processes.end(),
              [](const ProcessMemoryStats& a, const ProcessMemoryStats& b) { return a.pid < b.pid; });
    return result;
}

std::streamoff MemoryManager::lineOffset(std::uint64_t line) const noexcept {
    return static_cast<std::streamoff>(line * (LineWidth + 1));
}

// Pads to LineWidth so every line is the same length, then overwrites line n.
void MemoryManager::writeLineLocked(std::uint64_t line, const std::string& text) {
    std::string padded = text.substr(0, LineWidth);
    padded.resize(LineWidth, ' ');
    padded += '\n';
    store_.clear();
    store_.seekp(lineOffset(line));
    store_.write(padded.data(), static_cast<std::streamsize>(padded.size()));
    if (!store_) throw std::runtime_error("Cannot write to backing store '" + backingStorePath_ + "'.");
}

void MemoryManager::writeHeaderLocked() {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::ostringstream updated;
    updated << "Updated: " << std::put_time(&local, "%Y-%m-%d %H:%M:%S");
    writeLineLocked(0, "CSOPESY backing store");
    writeLineLocked(1, updated.str());
    writeLineLocked(2, "Page size: " + std::to_string(frameSize_) + " bytes");
    writeLineLocked(3, "Pages stored: " + std::to_string(storeSlots_.size()));
    writeLineLocked(4, "");
}

// Eviction: give the page a block (reuse a freed one if possible), write it.
void MemoryManager::storePageLocked(const PageKey& key, const std::uint8_t* bytes) {
    auto found = storeSlots_.find(key);
    if (found == storeSlots_.end()) {
        std::uint64_t slot = slotCount_;
        if (!freeSlots_.empty()) {
            slot = freeSlots_.back();
            freeSlots_.pop_back();
        } else {
            ++slotCount_;
        }
        found = storeSlots_.emplace(key, slot).first;
    }
    const auto first = HeaderLines + found->second * blockLines();
    char text[LineWidth + 1];
    std::snprintf(text, sizeof text, "[PID %llu | page %llu | virtual 0x%llX]",
                  static_cast<unsigned long long>(key.first), static_cast<unsigned long long>(key.second),
                  static_cast<unsigned long long>(key.second * frameSize_));
    writeLineLocked(first, text);
    for (std::uint64_t row = 0; row < frameSize_ / 16; ++row) {
        std::snprintf(text, sizeof text, "%04llX:", static_cast<unsigned long long>(row * 16));
        std::string line = text;
        for (std::uint64_t i = 0; i < 16; ++i) {
            std::snprintf(text, sizeof text, " %02X", bytes[row * 16 + i]);
            line += text;
        }
        writeLineLocked(first + 1 + row, line);
    }
    writeHeaderLocked();
    store_.flush();
}

// Page fault: read the page's hex rows back from the file.
bool MemoryManager::loadPageLocked(const PageKey& key, std::uint8_t* bytes) {
    const auto found = storeSlots_.find(key);
    if (found == storeSlots_.end()) return false;
    const auto first = HeaderLines + found->second * blockLines();
    std::string line(LineWidth, ' ');
    for (std::uint64_t row = 0; row < frameSize_ / 16; ++row) {
        store_.clear();
        store_.seekg(lineOffset(first + 1 + row));
        store_.read(&line[0], static_cast<std::streamsize>(LineWidth));
        if (!store_) throw std::runtime_error("Cannot read backing store '" + backingStorePath_ + "'.");
        // "0000: 2A 00 ..." -> byte i is at columns 6+3i and 7+3i.
        for (std::uint64_t i = 0; i < 16; ++i) {
            const int high = hexDigit(line[6 + 3 * i]), low = hexDigit(line[7 + 3 * i]);
            if (high < 0 || low < 0) throw std::runtime_error("Backing store '" + backingStorePath_ + "' is corrupted.");
            bytes[row * 16 + i] = static_cast<std::uint8_t>(high * 16 + low);
        }
    }
    return true;
}

// Page restored or process finished: blank its block and free it for reuse.
void MemoryManager::dropPageLocked(const PageKey& key) {
    const auto found = storeSlots_.find(key);
    if (found == storeSlots_.end()) return;
    const auto first = HeaderLines + found->second * blockLines();
    writeLineLocked(first, "[free block]");
    for (std::uint64_t row = 0; row < frameSize_ / 16; ++row) writeLineLocked(first + 1 + row, "");
    freeSlots_.push_back(found->second);
    storeSlots_.erase(found);
    writeHeaderLocked();
    store_.flush();
}

} // namespace csopesy
