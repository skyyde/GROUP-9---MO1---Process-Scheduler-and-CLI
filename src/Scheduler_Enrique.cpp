/*
 * CSOPESY Major Output 1
 * Assigned Member: Enrique
 * Phase: 4 - CPU Scheduler
 * File responsibility: Future implementation for CPU Scheduler.
 *
 * Features to implement:
 * - Background CPU tick loop that continues while console input waits
 * - Configurable logical CPU cores and shared READY queue
 * - FCFS and Round Robin scheduling; quantum expiration and preemption
 * - Dispatch processes; handle sleeping and resumption
 * - Execution delays, CPU core occupancy tracking, thread-safe scheduling
 *
 * 
 */
#include "Scheduler_Enrique.h"

#include "MemoryManager_Nicos.h"

#include <fstream>
#include <stdexcept>
#include <vector>

namespace csopesy {

CpuScheduler::CpuScheduler(const Config& config, ProcessRegistry& registry, MemoryManager* memory)
    : config_(config), registry_(registry), memory_(memory) {
    cores_.reserve(config_.numCpu);
    for (std::uint64_t id = 0; id < config_.numCpu; ++id) cores_.push_back(CpuCore{id, std::nullopt});
}

CpuScheduler::~CpuScheduler() { stop(); }

void CpuScheduler::start(std::chrono::milliseconds tickInterval) {
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (thread_.joinable()) return;
    if (tickInterval.count() <= 0) tickInterval = std::chrono::milliseconds{1};
    stopRequested_ = false;
    threadRunning_ = true;
    thread_ = std::thread(&CpuScheduler::threadMain, this, tickInterval);
}

void CpuScheduler::stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(threadMutex_);
        stopRequested_ = true;
    }
    wakeThread_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(threadMutex_);
    threadRunning_ = false;
}

bool CpuScheduler::running() const noexcept {
    std::lock_guard<std::mutex> lock(threadMutex_);
    return threadRunning_;
}

void CpuScheduler::threadMain(std::chrono::milliseconds interval) {
    auto next = std::chrono::steady_clock::now() + interval;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(threadMutex_);
            if (wakeThread_.wait_until(lock, next, [this] { return stopRequested_; })) return;
        }
        try {
            step();
        } catch (const std::exception& error) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                lastError_ = error.what();
            }
            std::lock_guard<std::mutex> lock(threadMutex_);
            threadRunning_ = false;
            return;
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                lastError_ = "Unknown scheduler error.";
            }
            std::lock_guard<std::mutex> lock(threadMutex_);
            threadRunning_ = false;
            return;
        }
        next += interval;
        const auto now = std::chrono::steady_clock::now();
        if (next < now) next = now;
    }
}

void CpuScheduler::admit(ProcessId pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (tasks_.count(pid)) throw ProcessError("Process is already admitted to the scheduler.");
    const auto record = registry_.findByPid(pid);
    if (!record) throw ProcessError("Unknown process ID.");
    if (record->state != ProcessState::READY) throw ProcessError("Only READY processes can be admitted.");
    if (!record->program.handle) throw ProcessError("Attach an instruction program before admitting.");

    Task task;
    task.name = record->name;
    task.program = record->program.handle;
    task.state.progress = record->progress;
    task.state.variables = record->variables;
    task.delayLeft = record->remainingExecutionDelay;
    task.state.memory = memory_; // MO2: READ/WRITE target this process's address space.
    task.state.pid = pid;
    normalizePosition(*task.program, task.state.progress);
    registry_.setProgress(pid, task.state.progress);

    tasks_.emplace(pid, std::move(task));
    if (isFinished(*tasks_.at(pid).program, tasks_.at(pid).state.progress)) {
        finishLocked(pid);
        return;
    }
    enqueueLocked(pid);
}

void CpuScheduler::enqueueLocked(ProcessId pid) {
    if (!queued_.insert(pid).second) return;
    ready_.push_back(pid);
}

void CpuScheduler::finishLocked(ProcessId pid) {
    registry_.complete(pid);
    tasks_.erase(pid);
}

void CpuScheduler::storeCountersLocked(ProcessId pid, const Task& task) {
    registry_.setExecutionCounters(pid, task.quantumLeft, task.delayLeft);
}

void CpuScheduler::step() {
    std::function<void(std::uint64_t)> observer;
    std::uint64_t tick = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tickLocked();
        tick = tick_;
        observer = observer_;
    }
    if (observer) observer(tick);
}

std::uint64_t CpuScheduler::runUntilIdle(std::uint64_t maxTicks) {
    std::uint64_t ran = 0;
    while (ran < maxTicks && !idle()) {
        step();
        ++ran;
    }
    return ran;
}

void CpuScheduler::tickLocked() {
    ++tick_;

    // 1. Wake or count down sleepers.
    std::vector<ProcessId> stillSleeping;
    for (const auto pid : sleeping_) {
        auto& task = tasks_.at(pid);
        bool pageFaultWait = false;
        if (task.sleepLeft == 0) {
            registry_.wake(pid);
            if (isFinished(*task.program, task.state.progress)) finishLocked(pid);
            else enqueueLocked(pid);
        } else {
            --task.sleepLeft;
            registry_.setSleepTicks(pid, task.sleepLeft);
            stillSleeping.push_back(pid);
        }
    }
    sleeping_ = std::move(stillSleeping);

    // 2. Dispatch READY processes only if their memory allocation
    // can fit in physical RAM.
    const auto memoryStats = memory_ ? std::optional(memory_->stats()) : std::nullopt;
    const std::uint64_t totalMemory = memoryStats
        ? memoryStats->frameCount * memoryStats->frameSize
        : 0;

    for (auto& core : cores_) {
        if (core.occupied() || ready_.empty()) continue;

        const auto attempts = ready_.size();

        for (std::size_t i = 0; i < attempts; ++i) {
            const auto pid = ready_.front();
            ready_.pop_front();

            bool canFit = true;

            if (memoryStats) {
                for (const auto& process : memoryStats->processes) {
                    if (process.pid == pid && process.size > totalMemory) {
                        canFit = false;
                        break;
                    }
                }
            }

            if (!canFit) {
                ready_.push_back(pid);
                continue;
            }

            queued_.erase(pid);
            registry_.dispatch(pid, core.id);
            core.process = pid;

            auto& task = tasks_.at(pid);
            task.quantumLeft =
                config_.scheduler == SchedulerPolicy::RoundRobin
                    ? config_.quantumCycles
                    : 0;

            storeCountersLocked(pid, task);
            break;
        }
    }

    // 3. Run one cycle on every busy core. A core holding a process counts as
    // active even while busy-waiting or handling a page fault.
    for (auto& core : cores_) {
        if (core.occupied()) {
            ++activeTicks_;
            runCycleLocked(core);
        } else {
            ++idleTicks_;
        }
    }
    // MO2: keep csopesy-backing-store.txt current without rewriting it per eviction.
    if (memory_) memory_->flushBackingStoreIfDue();
}

bool CpuScheduler::pagesReadyLocked(ProcessId pid, Task& task) {
    if (!memory_ || !memory_->isAllocated(pid)) return true;
    normalizePosition(*task.program, task.state.progress);
    if (isFinished(*task.program, task.state.progress)) return true;
    const auto& ins = task.program->slot(task.state.progress.currentInstruction).instruction;

    // Variables live in the symbol table, so any instruction that reads or
    // writes one needs that page; READ/WRITE also need the addressed page(s).
    bool usesVariables = false;
    switch (ins.opcode) {
    case Opcode::Print: usesVariables = ins.printVariable.has_value(); break;
    case Opcode::Declare:
    case Opcode::Add:
    case Opcode::Subtract:
    case Opcode::Read: usesVariables = true; break;
    case Opcode::Write: usesVariables = ins.first.isVariable(); break;
    default: break;
    }
    std::vector<std::uint64_t> pages;
    if (usesVariables) pages = memory_->symbolTablePages(pid);
    if (ins.opcode == Opcode::Read || ins.opcode == Opcode::Write) {
        // Out-of-range pages are ignored here; executeNext reports the violation.
        for (const auto page : memory_->pagesFor(ins.address)) pages.push_back(page);
    }

    if (pages.empty()) return true;

for (int pass = 0; pass < 4; ++pass) {
    if (memory_->ensureResident(pid, pages) == 0) return true;
}
return false;
}

void CpuScheduler::runCycleLocked(CpuCore& core) {
    const auto pid = *core.process;
    auto& task = tasks_.at(pid);

    bool pageFaultWait = false;
    if (task.delayLeft > 0) {
        // Busy wait: keeps the core, no instruction runs.
        --task.delayLeft;
    } else if (!pagesReadyLocked(pid, task)) {
        pageFaultWait = true;
        
        // Page fault: this cycle brought the page(s) in; the same instruction
        // is retried next cycle, repeating until its pages are resident.
    } else {
        const auto now = std::chrono::system_clock::now();
        const auto result = executeNext(*task.program, task.state, task.name, core.id, now);
        if (result.accessViolation) {
            // Shut the process down, free its core and memory, keep the record for screen -r.
            core.process.reset();
            registry_.shutdownForViolation(pid, now, result.violationAddress);
            tasks_.erase(pid);
            return;
        }
        for (const auto& write : result.writes) registry_.setVariable(pid, write.first, write.second);
        if (result.log) registry_.appendLog(pid, *result.log);
        registry_.setProgress(pid, task.state.progress);

        if (result.sleepTicks) {
            task.sleepLeft = *result.sleepTicks;
            task.delayLeft = 0;
            task.quantumLeft = 0;
            storeCountersLocked(pid, task);
            registry_.sleep(pid, task.sleepLeft);
            sleeping_.push_back(pid);
            core.process.reset();
            return;
        }
        if (result.finished) {
            core.process.reset();
            finishLocked(pid);
            return;
        }
        task.delayLeft = config_.delaysPerExec;
    }

    if (config_.scheduler == SchedulerPolicy::RoundRobin && !pageFaultWait) {
        // Busy-wait cycles count toward the quantum.
        if (task.quantumLeft > 0) --task.quantumLeft;
        if (task.quantumLeft == 0) {
            storeCountersLocked(pid, task);
            registry_.releaseToReady(pid);
            core.process.reset();
            enqueueLocked(pid);
            return;
        }
    }
    storeCountersLocked(pid, task);
}

std::uint64_t CpuScheduler::tickCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tick_;
}

std::vector<CpuCore> CpuScheduler::cores() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cores_;
}

std::vector<ProcessId> CpuScheduler::readyQueue() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {ready_.begin(), ready_.end()};
}

std::vector<ProcessId> CpuScheduler::sleeping() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sleeping_;
}

bool CpuScheduler::idle() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tasks_.empty();
}

std::string CpuScheduler::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastError_;
}

std::uint64_t CpuScheduler::idleCpuTicks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return idleTicks_;
}

std::uint64_t CpuScheduler::activeCpuTicks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeTicks_;
}

// Lock order matches the tick path: scheduler -> registry -> memory.
MemoryReport CpuScheduler::memoryReport() const {
    std::lock_guard<std::mutex> lock(mutex_);
    MemoryReport report;
    report.schedulerError = lastError_;
    report.totalCores = cores_.size();
    for (const auto& core : cores_) report.busyCores += core.occupied() ? 1 : 0;
    report.idleTicks = idleTicks_;
    report.activeTicks = activeTicks_;
    report.totalTicks = idleTicks_ + activeTicks_;

    const auto records = registry_.allSnapshots();
    std::map<ProcessId, const Process*> unfinished;
    for (const auto& record : records) {
        if (record.state == ProcessState::FINISHED) continue;
        if (record.state == ProcessState::RUNNING) ++report.activeProcesses;
        else ++report.inactiveProcesses;
        unfinished.emplace(record.pid, &record);
    }

    report.totalMemory = config_.maxOverallMem;
    report.frameSize = config_.memPerFrame;
    report.totalFrames = config_.memPerFrame ? config_.maxOverallMem / config_.memPerFrame : 0;
    if (!memory_) return report;
    const auto stats = memory_->stats();
    report.frameSize = stats.frameSize;
    report.totalFrames = stats.frameCount;
    report.usedFrames = stats.framesInUse;
    report.pagedIn = stats.pagedIn;
    report.pagedOut = stats.pagedOut;
    for (const auto& line : stats.processes) {
        const auto found = unfinished.find(line.pid);
        if (found == unfinished.end()) continue;
        ProcessMemoryUsage usage;
        usage.pid = line.pid;
        usage.name = found->second->name;
        usage.state = found->second->state;
        usage.memorySize = line.size;
        usage.pageCount = line.pageCount;
        usage.residentPages = line.residentPages;
        usage.frameSize = stats.frameSize;
        report.processes.push_back(std::move(usage));
    }
    return report;
}

void CpuScheduler::setTickObserver(std::function<void(std::uint64_t)> observer) {
    std::lock_guard<std::mutex> lock(mutex_);
    observer_ = std::move(observer);
}

SchedulerBackend::SchedulerBackend(ProgramSourceOptions options, std::chrono::milliseconds tickInterval)
    : options_(std::move(options)), tickInterval_(tickInterval),
      rng_(options_.seed ? *options_.seed : std::random_device{}()) {}

SchedulerBackend::~SchedulerBackend() { shutdown(); }

void SchedulerBackend::initialize(const Config& config, ProcessRegistry& registry) {
    if (scheduler_) throw std::logic_error("Scheduler backend is already initialized.");
    config_ = config;
    registry_ = &registry;
    memory_ = std::make_unique<MemoryManager>(config, backingStorePath_);
    registry.setMemoryManager(memory_.get());
    scheduler_ = std::make_unique<CpuScheduler>(config, registry, memory_.get());
    generator_ = std::make_unique<AutoGenerator>(config.batchProcessFreq, registry,
                                                 [this](const std::string& name) { createProcess(name); });
    scheduler_->setTickObserver([this](std::uint64_t tick) { generator_->onTick(tick); });
    scheduler_->start(tickInterval_);
}

void SchedulerBackend::shutdown() noexcept {
    if (generator_) generator_->stop();
    if (scheduler_) scheduler_->stop();
}

RuntimeStatus SchedulerBackend::status() const {
    RuntimeStatus result;
    if (scheduler_) result.scheduler = scheduler_->running() ? ServiceState::Running : ServiceState::Stopped;
    if (generator_) result.generation = generator_->enabled() ? ServiceState::Running : ServiceState::Stopped;
    return result;
}

std::shared_ptr<const InstructionProgram> SchedulerBackend::programFor(const std::string& name,
                                                                     std::uint64_t memorySize) {
    if (!options_.programDirectory.empty()) {
        const auto path = options_.programDirectory + "/" + name + ".txt";
        if (std::ifstream(path).good()) return loadProgramFile(path);
    }
    // MO2: READ/WRITE addresses stay in [0, memorySize - 2] so generated processes stay alive.
    return generateProgram(config_->minIns, config_->maxIns, rng_, options_.mode,
                           memorySize >= 2 ? memorySize - 2 : 0);
}

ProcessId SchedulerBackend::admitNew(const std::string& name,
                                     std::shared_ptr<const InstructionProgram> program,
                                     std::uint64_t memorySize) {
    const auto pid = registry_->createProcess(name, program->processProgram(program), memorySize);
    scheduler_->admit(pid);
    return pid;
}

ProcessId SchedulerBackend::createProcess(const std::string& name) {
    std::lock_guard<std::mutex> lock(createMutex_);
    if (!scheduler_ || !registry_) throw std::logic_error("Initialize the scheduler before creating processes.");
    const auto memorySize = rollMemorySize();
    return admitNew(name, programFor(name, memorySize), memorySize);
}

ProcessId SchedulerBackend::createProcess(const std::string& name, std::uint64_t memorySize) {
    std::lock_guard<std::mutex> lock(createMutex_);
    if (!scheduler_ || !registry_) throw std::logic_error("Initialize the scheduler before creating processes.");
    return admitNew(name, programFor(name, memorySize), memorySize);
}

// MO2 screen -c: the user's 1-50 instructions replace the generated program.
ProcessId SchedulerBackend::createProcess(const std::string& name, std::uint64_t memorySize,
                                          const std::string& instructions) {
    std::lock_guard<std::mutex> lock(createMutex_);
    if (!scheduler_ || !registry_) throw std::logic_error("Initialize the scheduler before creating processes.");
    return admitNew(name, compileCustomProgram(instructions), memorySize);
}

std::optional<MemoryReport> SchedulerBackend::memoryReport() const {
    if (!scheduler_) return std::nullopt;
    return scheduler_->memoryReport();
}

// scheduler-start processes roll a power-of-2 size within the configured range.
std::uint64_t SchedulerBackend::rollMemorySize() {
    std::vector<std::uint64_t> choices;
    for (std::uint64_t size = config_->minMemPerProc;
         size > 0 && size <= config_->maxMemPerProc; size *= 2) {
        choices.push_back(size);
    }
    if (choices.empty()) return config_->minMemPerProc;
    return choices[rng_() % choices.size()];
}

void SchedulerBackend::startGeneration() {
    if (!generator_) throw std::logic_error("Initialize the scheduler before starting generation.");
    generator_->start();
}

void SchedulerBackend::stopGeneration() {
    if (generator_) generator_->stop();
}

}
