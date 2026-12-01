// Nicos - MO2: emulated RAM, frames and per-process virtual memory.
// Demand paging, backing store and paging counters added by Kyla (see MO2-HANDOFF.md).
#include "MemoryManager_Nicos.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace csopesy {

MemoryManager::MemoryManager(const Config& config, std::string backingStorePath)
    : frameSize_(config.memPerFrame),
      frameCount_(config.maxOverallMem / config.memPerFrame),
      backingStorePath_(std::move(backingStorePath)),
      frames_(config.maxOverallMem / config.memPerFrame, false),
      ram_(static_cast<std::size_t>(config.maxOverallMem / config.memPerFrame * config.memPerFrame), 0),
      frameOwner_(config.maxOverallMem / config.memPerFrame) {
    std::lock_guard<std::mutex> lock(mutex_);
    saveBackingStoreLocked(); // The file exists (empty) from initialization on.
}

MemoryManager::~MemoryManager() { flushBackingStore(); }

void MemoryManager::markBackingDirtyLocked() noexcept {
    backingDirty_ = true;
    if (std::chrono::steady_clock::now() - lastSave_ >= BackingStoreSaveInterval) saveBackingStoreLocked();
}

void MemoryManager::flushBackingStoreIfDue() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (backingDirty_ && std::chrono::steady_clock::now() - lastSave_ >= BackingStoreSaveInterval) {
        saveBackingStoreLocked();
    }
}

void MemoryManager::flushBackingStore() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (backingDirty_) saveBackingStoreLocked();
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
    bool backingChanged = false;
    for (auto it = backingStore_.begin(); it != backingStore_.end();) {
        if (it->first.first == pid) { it = backingStore_.erase(it); backingChanged = true; }
        else ++it;
    }
    processes_.erase(found);
    if (backingChanged) markBackingDirtyLocked();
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

std::uint64_t MemoryManager::ensureResident(ProcessId pid, const std::vector<std::uint64_t>& pages) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || frameCount_ == 0) return 0;
    auto& table = found->second.pageTable;

    std::set<std::uint64_t> wanted;
    for (const auto page : pages) {
        if (page < table.size()) wanted.insert(page);
    }
    // With fewer frames than needed pages, the extra pages are accessed in the
    // backing store instead of thrashing forever.
    while (wanted.size() > frameCount_) wanted.erase(std::prev(wanted.end()));

    std::uint64_t faults = 0;
    const auto backingBefore = pagedOut_;
    bool backingChanged = false;
    for (const auto page : wanted) {
        if (table[page].resident) continue;
        ++faults;
        ++pageFaults_;
        const auto frame = takeFrameLocked(wanted, pid);
        const PageKey key{pid, page};
        auto* destination = ram_.data() + frame * frameSize_;
        const auto stored = backingStore_.find(key);
        if (stored != backingStore_.end()) {
            std::copy(stored->second.begin(), stored->second.end(), destination);
            backingStore_.erase(stored);
            backingChanged = true;
        } else {
            std::fill(destination, destination + frameSize_, std::uint8_t{0});
        }
        frames_[frame] = true;
        frameOwner_[frame] = key;
        fifo_.push_back(frame);
        table[page] = PageTableEntry{true, frame};
        ++pagedIn_;
        pinned_.insert(key);
    }
    if (faults == 0) {
        for (const auto page : wanted) pinned_.erase({pid, page}); // About to be used.
    }
    if (backingChanged || pagedOut_ != backingBefore) markBackingDirtyLocked();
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
    backingStore_[key].assign(source, source + frameSize_);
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

std::uint8_t& MemoryManager::byteLocked(ProcessId pid, std::uint64_t address) {
    auto& table = processes_.at(pid).pageTable;
    const auto page = address / frameSize_;
    const auto offset = address % frameSize_;
    const auto& entry = table.at(page);
    if (entry.resident) return ram_[entry.frame * frameSize_ + offset];
    auto& bytes = backingStore_[{pid, page}]; // Never-loaded pages start zeroed.
    if (bytes.empty()) bytes.assign(frameSize_, 0);
    return bytes[offset];
}

std::uint16_t MemoryManager::read(ProcessId pid, std::uint64_t address) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || found->second.size < 2 || address > found->second.size - 2) {
        throw MemoryAccessViolationError(pid, address);
    }
    const auto readByte = [&](std::uint64_t at) -> std::uint16_t {
        const auto page = at / frameSize_;
        const auto& entry = found->second.pageTable.at(page);
        if (entry.resident) return ram_[entry.frame * frameSize_ + at % frameSize_];
        const auto stored = backingStore_.find({pid, page});
        return stored == backingStore_.end() ? 0 : stored->second[at % frameSize_];
    };
    return static_cast<std::uint16_t>(readByte(address) | (readByte(address + 1) << 8));
}

void MemoryManager::write(ProcessId pid, std::uint64_t address, std::uint16_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    if (found == processes_.end() || found->second.size < 2 || address > found->second.size - 2) {
        throw MemoryAccessViolationError(pid, address);
    }
    const bool resident = found->second.pageTable.at(address / frameSize_).resident &&
                          found->second.pageTable.at((address + 1) / frameSize_).resident;
    byteLocked(pid, address) = static_cast<std::uint8_t>(value & 0xff);
    byteLocked(pid, address + 1) = static_cast<std::uint8_t>(value >> 8);
    if (!resident) markBackingDirtyLocked();
}

void MemoryManager::writeSymbol(ProcessId pid, std::uint64_t slot, std::uint16_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = processes_.find(pid);
    const auto address = slot * 2;
    if (found == processes_.end() || slot >= MaxVariables || address + 1 >= found->second.size) return;
    const bool resident = found->second.pageTable.at(address / frameSize_).resident &&
                          found->second.pageTable.at((address + 1) / frameSize_).resident;
    byteLocked(pid, address) = static_cast<std::uint8_t>(value & 0xff);
    byteLocked(pid, address + 1) = static_cast<std::uint8_t>(value >> 8);
    if (!resident) markBackingDirtyLocked();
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

// Human-readable dump of every page currently in the backing store.
void MemoryManager::saveBackingStoreLocked() noexcept {
    backingDirty_ = false;
    lastSave_ = std::chrono::steady_clock::now();
    if (backingStorePath_.empty()) return;
    try {
        std::ostringstream out;
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
        out << "CSOPESY backing store\n"
            << "Updated: " << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << '\n'
            << "Page size: " << frameSize_ << " bytes\n"
            << "Pages stored: " << backingStore_.size() << "\n";
        for (const auto& entry : backingStore_) {
            out << "\n[PID " << entry.first.first << " | page " << entry.first.second
                << " | virtual 0x" << std::hex << std::uppercase << entry.first.second * frameSize_
                << std::dec << std::nouppercase << "]\n";
            for (std::size_t row = 0; row < entry.second.size(); row += 16) {
                out << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << row << ':';
                for (std::size_t i = row; i < row + 16 && i < entry.second.size(); ++i) {
                    out << ' ' << std::setw(2) << static_cast<unsigned>(entry.second[i]);
                }
                out << std::dec << std::nouppercase << std::setfill(' ') << '\n';
            }
        }
        std::ofstream file(backingStorePath_, std::ios::trunc);
        file << out.str();
    } catch (...) {
        // The backing store file is a debugging view; memory state stays in RAM.
    }
}

} // namespace csopesy
