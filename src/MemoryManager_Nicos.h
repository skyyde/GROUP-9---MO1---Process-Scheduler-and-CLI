// Nicos - MO2: emulated RAM, frames and per-process virtual memory.
// Demand paging, backing store and paging counters (Enrique's tasks 8-10)
// were added by Kyla so process-smi / vmstat could be built; see MO2-HANDOFF.md.
#pragma once

#include "Process_Kyla.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace csopesy {

inline constexpr const char* DefaultBackingStorePath = "csopesy-backing-store.txt";

// READ/WRITE outside a process's address space.
class MemoryAccessViolationError : public std::runtime_error {
public:
    MemoryAccessViolationError(ProcessId pid, std::uint64_t address)
        : std::runtime_error("Memory access violation."), pid_(pid), address_(address) {}
    ProcessId pid() const noexcept { return pid_; }
    std::uint64_t address() const noexcept { return address_; }
private:
    ProcessId pid_;
    std::uint64_t address_;
};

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

// Per-process line of a memory report.
struct ProcessMemoryStats {
    ProcessId pid = 0;
    std::uint64_t size = 0;
    std::uint64_t pageCount = 0;
    std::uint64_t residentPages = 0;
};

// Detached copy of the memory manager's counters, taken under one lock.
struct MemoryStats {
    std::uint64_t frameSize = 0;
    std::uint64_t frameCount = 0;
    std::uint64_t framesInUse = 0;
    std::uint64_t pagedIn = 0;  // Pages brought into a frame (every page fault).
    std::uint64_t pagedOut = 0; // Victim pages written to the backing store.
    std::uint64_t pageFaults = 0;
    std::vector<ProcessMemoryStats> processes;
};

// Emulated RAM of max-overall-mem bytes divided into mem-per-frame frames.
// Virtual address layout of every process: bytes [0, 64) hold the symbol
// table (32 uint16 variables); READ/WRITE may use any address in [0, size).
// uint16 values are stored little-endian in 2 bytes.
class MemoryManager {
public:
    explicit MemoryManager(const Config& config,
                           std::string backingStorePath = DefaultBackingStorePath);

    std::uint64_t frameSize() const noexcept { return frameSize_; }
    std::uint64_t frameCount() const noexcept { return frameCount_; }
    std::uint64_t framesInUse() const;

    // Creates the virtual page table of a process; throws if it already exists.
    // No frame is used until a page fault brings a page in.
    void allocateProcess(ProcessId pid, std::uint64_t memorySize);
    // Releases resident frames, backing-store pages and the page table.
    void freeProcess(ProcessId pid) noexcept;
    bool isAllocated(ProcessId pid) const;
    // Returns an empty record for processes without an address space.
    ProcessMemory processMemory(ProcessId pid) const;

    // Demand paging. Makes every listed virtual page resident, evicting victims
    // (FIFO) to the backing store when no frame is free. Returns the number of
    // page faults handled; 0 means the pages were already resident and the
    // instruction may run now. Pages outside the address space are ignored.
    std::uint64_t ensureResident(ProcessId pid, const std::vector<std::uint64_t>& pages);
    // Virtual pages touched by a uint16 access at `address` (1 or 2 pages).
    std::vector<std::uint64_t> pagesFor(std::uint64_t address) const;
    // Pages holding the 64-byte symbol table.
    std::vector<std::uint64_t> symbolTablePages(ProcessId pid) const;

    // uint16 data access. Throws MemoryAccessViolationError when [address,
    // address + 1] is outside the address space. Uninitialized memory reads 0.
    // Non-resident pages are read/written in the backing store (no fault).
    std::uint16_t read(ProcessId pid, std::uint64_t address);
    void write(ProcessId pid, std::uint64_t address, std::uint16_t value);
    // Mirrors a variable into its symbol-table slot (slot * 2). Ignored when
    // the process has no address space or the slot is outside the table.
    void writeSymbol(ProcessId pid, std::uint64_t slot, std::uint16_t value);

    MemoryStats stats() const;
    const std::string& backingStorePath() const noexcept { return backingStorePath_; }
    // The backing store file is rewritten at most every BackingStoreSaveInterval,
    // so heavy paging does not slow the CPU ticks. The scheduler calls
    // flushBackingStoreIfDue() each tick; flushBackingStore() writes immediately.
    void flushBackingStoreIfDue();
    void flushBackingStore();
    ~MemoryManager();

private:
    using PageKey = std::pair<ProcessId, std::uint64_t>; // (pid, virtual page)

    const std::uint64_t frameSize_;
    const std::uint64_t frameCount_;
    const std::string backingStorePath_;
    mutable std::mutex mutex_;
    std::vector<bool> frames_;            // Occupancy of each physical frame.
    std::vector<std::uint8_t> ram_;       // frameCount * frameSize bytes.
    std::vector<PageKey> frameOwner_;     // Page held by each occupied frame.
    std::deque<std::uint64_t> fifo_;      // Occupied frames, oldest load first.
    std::fstream store_;                          // The backing store file, kept open.
    std::map<PageKey, std::uint64_t> storeSlots_; // Evicted page -> its block in the file.
    std::vector<std::uint64_t> freeSlots_;        // Blocks freed for reuse.
    std::uint64_t slotCount_ = 0;                 // Blocks ever created.
    std::set<PageKey> pinned_;            // Faulted in, not yet used: evict last.
    std::unordered_map<ProcessId, ProcessMemory> processes_;
    std::uint64_t pagedIn_ = 0;
    std::uint64_t pagedOut_ = 0;
    std::uint64_t pageFaults_ = 0;

    // Helpers below require the lock.
    std::uint8_t readByteLocked(ProcessId pid, std::uint64_t address);
    void writeByteLocked(ProcessId pid, std::uint64_t address, std::uint8_t value);
    std::uint64_t takeFrameLocked(const std::set<std::uint64_t>& keepPages, ProcessId pid);
    void evictLocked(std::uint64_t frame);
    void releaseFrameLocked(std::uint64_t frame);
    std::uint64_t blockLines() const noexcept { return 1 + frameSize_ / 16; }
    std::streamoff lineOffset(std::uint64_t line) const noexcept;
    void writeLineLocked(std::uint64_t line, const std::string& text);
    void writeHeaderLocked();
    void storePageLocked(const PageKey& key, const std::uint8_t* bytes);
    bool loadPageLocked(const PageKey& key, std::uint8_t* bytes);
    void dropPageLocked(const PageKey& key);
};

} // namespace csopesy
