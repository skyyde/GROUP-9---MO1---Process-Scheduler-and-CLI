// Nicos - MO2: emulated RAM, frames and per-process virtual memory.
#include "MemoryManager_Nicos.h"

#include <algorithm>

namespace csopesy {

MemoryManager::MemoryManager(const Config& config)
    : frameSize_(config.memPerFrame),
      frameCount_(config.maxOverallMem / config.memPerFrame),
      frames_(config.maxOverallMem / config.memPerFrame, false) {}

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
    for (const auto& page : found->second.pageTable) {
        if (page.resident && page.frame < frames_.size()) frames_[page.frame] = false;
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

} // namespace csopesy