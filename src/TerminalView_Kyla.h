// Kyla - terminal presentation only; no instruction execution or scheduling.
#pragma once

#include "Process_Kyla.h"
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

namespace csopesy {

enum class ServiceState { Unavailable, Stopped, Running };
struct RuntimeStatus {
    ServiceState scheduler = ServiceState::Unavailable;
    ServiceState generation = ServiceState::Unavailable;
};

// Registry core assignments are the occupancy source of truth. Capture all
// records under one lock, then format the detached value outside that lock.
struct UtilizationSnapshot {
    std::uint64_t totalCores;
    std::vector<Process> processes;
};

// MO2: one process with an address space (dispatched at least once, unfinished).
struct ProcessMemoryUsage {
    ProcessId pid = 0;
    std::string name;
    ProcessState state = ProcessState::READY;
    std::uint64_t memorySize = 0;    // Allocated virtual memory in bytes.
    std::uint64_t pageCount = 0;
    std::uint64_t residentPages = 0; // Pages currently in a physical frame.
    std::uint64_t frameSize = 0;
    std::uint64_t residentBytes() const noexcept { return residentPages * frameSize; }
};

// MO2: memory and CPU-tick figures for process-smi and vmstat, captured in one
// scheduler tick boundary so the totals and per-process lines agree.
struct MemoryReport {
    std::uint64_t totalMemory = 0; // max-overall-mem in bytes.
    std::uint64_t frameSize = 0;
    std::uint64_t totalFrames = 0;
    std::uint64_t usedFrames = 0;
    std::uint64_t totalCores = 0;
    std::uint64_t busyCores = 0;
    std::uint64_t activeProcesses = 0;   // RUNNING on a core.
    std::uint64_t inactiveProcesses = 0; // READY or SLEEPING.
    std::uint64_t idleTicks = 0;         // Core-ticks with no process.
    std::uint64_t activeTicks = 0;       // Core-ticks with a process (incl. busy-wait, page faults).
    std::uint64_t totalTicks = 0;        // idle + active = num-cpu * elapsed ticks.
    std::uint64_t pagedIn = 0;
    std::uint64_t pagedOut = 0;
    std::vector<ProcessMemoryUsage> processes;
    std::uint64_t usedMemory() const noexcept { return usedFrames * frameSize; }
    std::uint64_t freeMemory() const noexcept { return totalMemory - usedMemory(); }
    std::string schedulerError;
};

namespace terminal {
// Styling is opt-in per stream; reports and redirected output stay plain text.
void enableColor(std::ostream& output, bool enabled);
// Zero uses the current terminal width (88 columns for redirected streams).
void setWidth(std::ostream& output, unsigned columns);
void prompt(std::ostream& output, const std::string& name);
void banner(std::ostream& output);
void status(std::ostream& output, bool sessionActive, bool inputReady,
            bool configured, bool registryReady, RuntimeStatus runtime);
void configuration(std::ostream& output, const Config& config);
void commands(std::ostream& output);
void notice(std::ostream& output, const std::string& message);
void notice(std::ostream& output, const std::string& message, const std::string& kind);
void process(std::ostream& output, const Process& record);
// MO2 process screen: adds memory size and resident pages when known.
void process(std::ostream& output, const Process& record, const ProcessMemoryUsage* memory);
// MO2 main-menu commands.
void processSmi(std::ostream& output, const MemoryReport& report);
void vmstat(std::ostream& output, const MemoryReport& report);
std::string hexAddress(std::uint64_t address);
std::string clockTime(ProcessTime point); // HH:MM:SS
std::string utilization(const UtilizationSnapshot& snapshot);
// Screen presentation is independent of the unchanged on-disk report format.
void utilizationDashboard(std::ostream& output, const UtilizationSnapshot& snapshot);
void runtime(std::ostream& output, RuntimeStatus status);
} // namespace terminal
} // namespace csopesy
