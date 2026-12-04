/*
 * CSOPESY Major Output 1
 * Assigned Member: Enrique
 * Phase: 4 - CPU Scheduler
 * File responsibility: Future public interfaces for CPU Scheduler.
 *
 * Features to implement:
 * - Background CPU tick loop that continues while console input waits
 * - Configurable logical CPU cores and shared READY queue
 * - FCFS and Round Robin scheduling; quantum expiration and preemption
 * - Dispatch processes; handle sleeping and resumption
 * - Execution delays, CPU core occupancy tracking, thread-safe scheduling
 *
 * 
 * 
 */
//Phase 4: CPU scheduler
#pragma once

#include "AutoGenerator_Nicos.h"
#include "Console_Kyla.h"
#include "Instruction_Enrique.h"
#include "Process_Kyla.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace csopesy {

class MemoryManager;

inline constexpr std::chrono::milliseconds DefaultTickInterval{10};

struct CpuCore {
    std::uint64_t id = 0;
    std::optional<ProcessId> process;
    bool occupied() const noexcept { return process.has_value(); }
};

class CpuScheduler {
public:
    // MO2: with a memory manager, instructions run only after demand paging
    // makes their pages resident, and READ/WRITE use emulated memory.
    CpuScheduler(const Config& config, ProcessRegistry& registry, MemoryManager* memory = nullptr);
    ~CpuScheduler();
    CpuScheduler(const CpuScheduler&) = delete;
    CpuScheduler& operator=(const CpuScheduler&) = delete;

    void start(std::chrono::milliseconds tickInterval = DefaultTickInterval);
    void stop() noexcept;
    bool running() const noexcept;

    void admit(ProcessId pid);

    void step();
    std::uint64_t runUntilIdle(std::uint64_t maxTicks);

    std::uint64_t tickCount() const;
    std::vector<CpuCore> cores() const;
    std::vector<ProcessId> readyQueue() const;
    std::vector<ProcessId> sleeping() const;
    bool idle() const;
    std::string lastError() const;
    // MO2: per-core tick counters. Busy-wait and page-fault cycles count as active.
    std::uint64_t idleCpuTicks() const;
    std::uint64_t activeCpuTicks() const;
    // MO2: process-smi / vmstat data captured between two ticks.
    MemoryReport memoryReport() const;

    void setTickObserver(std::function<void(std::uint64_t)> observer);

private:
    struct Task {
        std::string name;
        std::shared_ptr<const InstructionProgram> program;
        ExecutionState state;
        std::uint64_t quantumLeft = 0;
        std::uint64_t delayLeft = 0;
        std::uint64_t sleepLeft = 0;
    };

    const Config config_;
    ProcessRegistry& registry_;
    MemoryManager* memory_ = nullptr; // Not owned.

    mutable std::mutex mutex_;
    std::uint64_t idleTicks_ = 0;
    std::uint64_t activeTicks_ = 0;
    std::vector<CpuCore> cores_;
    std::deque<ProcessId> ready_;
    std::set<ProcessId> queued_;
    std::vector<ProcessId> sleeping_;
    std::vector<ProcessId> memoryBlocked_;
    std::map<ProcessId, Task> tasks_;
    std::uint64_t tick_ = 0;
    std::function<void(std::uint64_t)> observer_;
    std::string lastError_;

    std::thread thread_;
    mutable std::mutex threadMutex_;
    std::condition_variable wakeThread_;
    bool stopRequested_ = false;
    bool threadRunning_ = false;

    void tickLocked();
    void enqueueLocked(ProcessId pid);
    void runCycleLocked(CpuCore& core);
    void finishLocked(ProcessId pid);
    void storeCountersLocked(ProcessId pid, const Task& task);
    // True when the next instruction's pages are resident; false when this
    // cycle was spent handling page faults (the instruction retries next cycle).
    bool pagesReadyLocked(ProcessId pid, Task& task);
    void threadMain(std::chrono::milliseconds interval);
};

struct ProgramSourceOptions {
    GeneratorMode mode = GeneratorMode::Random;
    std::string programDirectory = "programs";
    std::optional<std::uint64_t> seed;
};

class SchedulerBackend : public ConsoleBackend {
public:
    explicit SchedulerBackend(ProgramSourceOptions options = {},
                              std::chrono::milliseconds tickInterval = DefaultTickInterval);
    ~SchedulerBackend() override;

    void initialize(const Config& config, ProcessRegistry& registry) override;
    void shutdown() noexcept override;
    RuntimeStatus status() const override;
    ProcessId createProcess(const std::string& name) override;
    ProcessId createProcess(const std::string& name, std::uint64_t memorySize) override;
    ProcessId createProcess(const std::string& name, std::uint64_t memorySize,
                            const std::string& instructions) override;
    void startGeneration() override;
    void stopGeneration() override;
    std::optional<MemoryReport> memoryReport() const override;

    CpuScheduler* scheduler() noexcept { return scheduler_.get(); }
    MemoryManager* memory() noexcept { return memory_.get(); }
    // Generated programs keep READ/WRITE inside [0, memorySize).
    std::shared_ptr<const InstructionProgram> programFor(const std::string& name,
                                                         std::uint64_t memorySize = 0);
    // Tests point the backing store file at a temporary folder.
    void setBackingStorePath(std::string path) { backingStorePath_ = std::move(path); }

private:
    ProgramSourceOptions options_;
    std::chrono::milliseconds tickInterval_;
    std::optional<Config> config_;
    ProcessRegistry* registry_ = nullptr;
    std::unique_ptr<AutoGenerator> generator_;
    std::unique_ptr<CpuScheduler> scheduler_;
    std::unique_ptr<MemoryManager> memory_;
    std::mutex createMutex_;
    std::mt19937_64 rng_;
    std::string backingStorePath_ = "csopesy-backing-store.txt";

    ProcessId admitNew(const std::string& name, std::shared_ptr<const InstructionProgram> program,
                       std::uint64_t memorySize);

    std::uint64_t rollMemorySize();
};

}
