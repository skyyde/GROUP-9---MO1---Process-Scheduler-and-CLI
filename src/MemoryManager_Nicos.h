// Nicos - MO2: emulated RAM, frames and per-process virtual memory.
#pragma once

#include "Process_Kyla.h"

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace csopesy {

// One virtual page of a process address space; resident pages occupy a frame.
struct PageTableEntry {
    bool resident = false;
    std::uint64_t frame = 0; // Valid only while resident.
};

// Address space of a process: memory-size / mem-per-frame virtual pages.
struct ProcessMemory {
    std::uint64_t size = 0;
    std::vector<PageTableEntry> pageTable;
};

// Emulated RAM of max-overall-mem bytes divided into mem-per-frame frames.
class MemoryManager {
public:
    explicit MemoryManager(const Config& config);

    std::uint64_t frameSize() const noexcept { return frameSize_; }
    std::uint64_t frameCount() const noexcept { return frameCount_; }
    std::uint64_t framesInUse() const;

    // Creates the virtual page table of a process; throws if it already exists.
    void allocateProcess(ProcessId pid, std::uint64_t memorySize);
    // Releases resident frames and the page table; unknown IDs are ignored.
    void freeProcess(ProcessId pid) noexcept;
    bool isAllocated(ProcessId pid) const;
    // Returns an empty record for processes without an address space.
    ProcessMemory processMemory(ProcessId pid) const;

private:
    const std::uint64_t frameSize_;
    const std::uint64_t frameCount_;
    mutable std::mutex mutex_;
    std::vector<bool> frames_; // Occupancy of each physical frame.
    std::unordered_map<ProcessId, ProcessMemory> processes_;
};

} // namespace csopesy