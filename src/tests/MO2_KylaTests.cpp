// Kyla - MO2 task 22: memory manager, demand paging, backing store, READ/WRITE,
// symbol table, access violations, screen -c, process-smi and vmstat.
// Cases follow the examples in the MO2 spec (CSOPESY_Multitasking_OS.pdf).
#include "Console_Kyla.h"
#include "MemoryManager_Nicos.h"
#include "Scheduler_Enrique.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace csopesy;
namespace fs = std::filesystem;

namespace {
int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

fs::path tempDir() {
    static const fs::path dir = [] {
        const auto path = fs::temp_directory_path() /
            ("csopesy_mo2_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path);
        return path;
    }();
    return dir;
}

std::string readFile(const fs::path& path) {
    std::ifstream file(path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// Console boxes wrap long messages anywhere, so compare without layout characters.
std::string squash(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c != ' ' && c != '\n' && c != '\r' && c != '|' && c != '+' && c != '=' && c != '-') out += c;
    }
    return out;
}
bool says(const std::string& output, const std::string& fragment) {
    return squash(output).find(squash(fragment)) != std::string::npos;
}

std::string configText(std::uint64_t cpus, const char* scheduler, std::uint64_t quantum,
                       std::uint64_t maxOverall, std::uint64_t frame,
                       std::uint64_t minProc, std::uint64_t maxProc) {
    std::ostringstream out;
    out << "num-cpu " << cpus << "\nscheduler \"" << scheduler << "\"\nquantum-cycles " << quantum
        << "\nbatch-process-freq 1\nmin-ins 5\nmax-ins 10\ndelays-per-exec 0\n"
        << "max-overall-mem " << maxOverall << "\nmem-per-frame " << frame
        << "\nmin-mem-per-proc " << minProc << "\nmax-mem-per-proc " << maxProc << '\n';
    return out.str();
}

// A console initialized from a temporary config, optionally with the real backend.
struct Emulator {
    fs::path configPath;
    std::shared_ptr<SchedulerBackend> backend;
    std::unique_ptr<Console> console;
    std::ostringstream output;

    Emulator(const std::string& config, bool withBackend) {
        static int counter = 0;
        configPath = tempDir() / ("config_" + std::to_string(++counter) + ".txt");
        {
            std::ofstream file(configPath);
            file << config;
        }
        console = std::make_unique<Console>(configPath.string());
        if (withBackend) {
            ProgramSourceOptions options;
            options.programDirectory.clear();
            options.seed = 7;
            backend = std::make_shared<SchedulerBackend>(options, std::chrono::milliseconds(1));
            backend->setBackingStorePath((tempDir() / ("store_" + std::to_string(counter) + ".txt")).string());
            console->setBackend(backend);
        }
        run("initialize");
    }
    std::string run(const std::string& line) {
        output.str({});
        console->executeLine(line, output);
        return output.str();
    }
    ProcessRegistry& registry() { return console->processRegistry(); }
    const Config& config() { return *console->configuration(); }
    bool waitFinished(const std::string& name) {
        for (int i = 0; i < 3000; ++i) {
            const auto record = registry().findByName(name);
            if (record && record->state == ProcessState::FINISHED) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

void testConfig() {
    const auto parse = [](const std::string& text) {
        std::istringstream input(text);
        return parseConfig(input);
    };
    const auto rejects = [&](const std::string& text) {
        try { parse(text); return false; } catch (const ConfigError&) { return true; }
    };
    const auto config = parse(configText(4, "rr", 5, 16384, 256, 64, 4096));
    check(config.maxOverallMem == 16384 && config.memPerFrame == 256 &&
          config.minMemPerProc == 64 && config.maxMemPerProc == 4096, "memory settings are read");
    check(rejects(configText(4, "rr", 5, 16384, 100, 64, 4096)), "mem-per-frame must be a power of 2");
    check(rejects(configText(4, "rr", 5, 16384, 32, 64, 4096)), "mem-per-frame below 2^6 is rejected");
    check(rejects(configText(4, "rr", 5, 131072, 256, 64, 4096)), "max-overall-mem above 2^16 is rejected");
    check(rejects(configText(4, "rr", 5, 16384, 256, 4096, 64)), "min-mem-per-proc > max-mem-per-proc is rejected");
    check(!rejects(configText(1, "fcfs", 1, 64, 64, 64, 64)), "all memory settings at 2^6 are accepted");
    check(!rejects(configText(1, "fcfs", 1, 65536, 65536, 65536, 65536)), "all memory settings at 2^16 are accepted");
    // Virtual memory: a process may be larger than physical memory (demand paging).
    check(!rejects(configText(4, "rr", 5, 1024, 64, 64, 4096)), "max-mem-per-proc may exceed max-overall-mem");
    check(rejects(configText(4, "rr", 5, 64, 128, 64, 64)), "mem-per-frame larger than max-overall-mem is rejected");
}

void testCommandParsing() {
    const auto create = parseCommand("screen -s process1 256");
    check(create.type == CommandType::ScreenCreate && create.processName == "process1" && create.memorySize == 256,
          "screen -s <name> <mem> parses the memory size");
    check(parseCommand("screen -s process1").type == CommandType::Invalid, "screen -s without a size is rejected");

    const auto custom = parseCommand(
        R"x(screen -c process2 2048 "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)")x");
    check(custom.type == CommandType::ScreenCreateCustom && custom.memorySize == 2048 && !custom.defaultMemory,
          "spec screen -c sample is recognized");
    // The spec's literal sample has no size: screen -c process2 "DECLARE ...".
    const auto noSize = parseCommand(R"x(screen -c process2 "DECLARE varA 10; PRINT(\"a  b\")")x");
    check(noSize.type == CommandType::ScreenCreateCustom && noSize.defaultMemory &&
          noSize.processName == "process2", "screen -c without a memory size is accepted");
    check(noSize.instructions == "DECLARE varA 10; PRINT(\"a  b\")", "screen -c keeps instruction text exactly");
    check(parseCommand(R"(screen -c p 256 extra "DECLARE x 1")").type == CommandType::Invalid,
          "screen -c with an extra token before the instructions is invalid");
    check(parseCommand(R"(screen -c p abc "DECLARE x 1")").type == CommandType::Invalid,
          "screen -c with a non-numeric size is invalid");
    check(custom.instructions.find("PRINT(\"Result: \" + varC)") != std::string::npos,
          "escaped quotes in screen -c are unescaped");
    check(parseCommand(R"(screen -c p 256 "")").type == CommandType::Invalid, "screen -c with 0 instructions is invalid");
    std::string fifty, fiftyOne;
    for (int i = 0; i < 50; ++i) fifty += (i ? "; " : "") + std::string("DECLARE x 1");
    fiftyOne = fifty + "; DECLARE x 1";
    check(parseCommand("screen -c p 256 \"" + fifty + "\"").type == CommandType::ScreenCreateCustom,
          "screen -c accepts 50 instructions");
    const auto tooMany = parseCommand("screen -c p 256 \"" + fiftyOne + "\"");
    check(tooMany.type == CommandType::Invalid && tooMany.error == "invalid command",
          "screen -c with 51 instructions prints invalid command");
}

void testMemoryManager() {
    Emulator emu(configText(1, "fcfs", 1, 256, 64, 64, 256), false); // 4 frames of 64 B
    const auto storePath = tempDir() / "unit-store.txt";
    MemoryManager memory(emu.config(), storePath.string());
    check(memory.frameCount() == 4 && memory.frameSize() == 64, "frames = max-overall-mem / mem-per-frame");
    check(fs::exists(storePath), "backing store file exists from initialization");

    memory.allocateProcess(1, 256); // 4 pages
    check(memory.framesInUse() == 0, "allocation alone uses no frame (demand paging)");
    check(memory.read(1, 0x10) == 0, "uninitialized memory reads 0");
    memory.write(1, 0x10, 42);
    check(memory.read(1, 0x10) == 42, "WRITE then READ returns the value");
    check(memory.read(1, 254) == 0, "last uint16 inside the address space is valid");
    const auto violates = [&](ProcessId pid, std::uint64_t address) {
        try { memory.read(pid, address); return false; }
        catch (const MemoryAccessViolationError& error) { return error.address() == address; }
    };
    check(violates(1, 255) && violates(1, 256) && violates(1, 0x1000), "access past the address space is a violation");
    check(violates(99, 0), "access by a process without memory is a violation");

    check(memory.ensureResident(1, {0, 1, 2, 3}) == 4, "four page faults bring four pages in");
    check(memory.ensureResident(1, {0, 1, 2, 3}) == 0, "resident pages do not fault again");
    check(memory.framesInUse() == 4, "physical memory is full");

    memory.allocateProcess(2, 128);
    check(memory.ensureResident(2, {0}) == 1, "fault with full memory evicts a victim");
    auto stats = memory.stats();
    check(stats.pagedOut == 1 && stats.pagedIn == 5, "paged in / paged out are counted");
    check((memory.flushBackingStore(), readFile(storePath)).find("[PID 1 | page 0") != std::string::npos,
          "evicted page (FIFO oldest) is written to the backing store file");
    check(memory.read(1, 0x10) == 42, "data in an evicted page survives in the backing store");
    check(memory.ensureResident(1, {0}) == 1 && memory.read(1, 0x10) == 42, "page reloaded with its data");

    memory.writeSymbol(2, 1, 7);
    check(memory.read(2, 2) == 7, "symbol table slot 1 lives at bytes 2-3");

    memory.freeProcess(1);
    stats = memory.stats();
    check(stats.framesInUse == 1 && stats.processes.size() == 1, "finishing frees the process's frames");
    check((memory.flushBackingStore(), readFile(storePath)).find("[PID 1 ") == std::string::npos, "finishing removes its backing store pages");
}

void testSymbolTableLimit() {
    std::string text;
    for (int i = 1; i <= 33; ++i) text += "DECLARE(v" + std::to_string(i) + ", " + std::to_string(i) + ")\n";
    const auto program = parseAndCompile(text);
    ExecutionState state;
    for (int i = 0; i < 33; ++i) executeNext(*program, state, "limit", 0, std::chrono::system_clock::now());
    check(state.variables.size() == MaxVariables, "symbol table holds at most 32 variables");
    check(state.variables.count("v32") && !state.variables.count("v33"), "the 33rd declaration is ignored");
}

void testGeneratorUsesMemory() {
    std::mt19937_64 rng(11);
    bool sawMemory = false, inRange = true;
    for (int round = 0; round < 20; ++round) {
        const auto program = generateProgram(200, 200, rng, GeneratorMode::Random, 1022);
        for (std::uint64_t i = 0; i < program->staticInstructionCount(); ++i) {
            const auto& ins = program->slot(i).instruction;
            if (ins.opcode != Opcode::Read && ins.opcode != Opcode::Write) continue;
            sawMemory = true;
            inRange = inRange && ins.address <= 1022;
        }
    }
    check(sawMemory, "scheduler-start programs include READ/WRITE");
    check(inRange, "generated addresses stay inside the process memory");
}

// Spec example: physical memory is smaller than what the processes touch, so
// page faults evict victims and every instruction still sees the right data.
void testDemandPagingUnderPressure() {
    Emulator emu(configText(1, "rr", 2, 256, 64, 64, 256), false); // 4 frames
    const auto storePath = tempDir() / "paging-store.txt";
    MemoryManager memory(emu.config(), storePath.string());
    emu.registry().setMemoryManager(&memory);
    CpuScheduler scheduler(emu.config(), emu.registry(), &memory);

    const std::string text =
        "DECLARE a 0; WRITE 0x40 11; WRITE 0x100 22; WRITE 0x200 33; WRITE 0x300 44; "
        "READ a 0x40; PRINT(\"v\" + a); READ a 0x100; PRINT(\"v\" + a); "
        "READ a 0x200; PRINT(\"v\" + a); READ a 0x300; PRINT(\"v\" + a)";
    std::vector<ProcessId> pids;
    for (int i = 0; i < 3; ++i) {
        const auto program = compileCustomProgram(text);
        pids.push_back(emu.registry().createProcess("pg" + std::to_string(i), program->processProgram(program), 1024));
        scheduler.admit(pids.back());
    }

    for (int i = 0; i < 6; ++i) scheduler.step();
    const auto mid = scheduler.memoryReport();
    check(!mid.processes.empty() && mid.usedFrames > 0, "process-smi data lists processes holding memory");
    check(mid.idleTicks + mid.activeTicks == scheduler.tickCount() * emu.config().numCpu,
          "idle + active cpu ticks = total cpu ticks");
    check(mid.activeProcesses + mid.inactiveProcesses == 3, "active + inactive covers every unfinished process");

    scheduler.runUntilIdle(100000);
    check(scheduler.idle(), "all paging processes finish");
    bool correct = true;
    for (const auto pid : pids) {
        // Keep the returned copy alive: looping over a member of the temporary dangles.
        const auto record = emu.registry().findByPid(pid);
        std::vector<std::string> logs;
        for (const auto& log : record->printLogs) logs.push_back(log.message);
        if (logs != std::vector<std::string>{"v11", "v22", "v33", "v44"}) {
            correct = false;
            std::cerr << "  pid " << pid << " executed " << record->progress.executedInstructions
                      << (record->memoryAccessViolationAt
                              ? ", violation at " + std::to_string(record->memoryAccessViolationAddress)
                              : std::string{})
                      << ", logged:";
            for (const auto& log : logs) std::cerr << ' ' << log;
            std::cerr << '\n';
        }
    }
    check(correct, "every READ after eviction returns the value written before it");
    const auto end = scheduler.memoryReport();
    check(end.pagedOut > 0 && end.pagedIn > end.pagedOut, "memory pressure causes page-outs");
    check(end.usedFrames == 0 && end.processes.empty(), "all memory is released after the processes finish");
    check((memory.flushBackingStore(), readFile(storePath)).find("Pages stored: 0") != std::string::npos, "backing store is empty at the end");
}

// Console-level checks with the real backend running in the background.
void testConsoleCommands() {
    Emulator before(configText(1, "fcfs", 1, 1024, 64, 64, 1024), true);
    {
        Console fresh(before.configPath.string());
        std::ostringstream out;
        fresh.executeLine("vmstat", out);
        check(says(out.str(), "Please initialize the emulator first."), "vmstat is rejected before initialize");
    }

    Emulator emu(configText(1, "fcfs", 1, 1024, 64, 64, 1024), true);
    for (const char* size : {"63", "100", "131072", "0"}) {
        check(says(emu.run(std::string("screen -s bad") + size + " " + size), "invalid memory allocation"),
              std::string("screen -s with ") + size + " prints invalid memory allocation");
    }

    emu.run(R"x(screen -c good 2048 "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)")x");
    check(emu.console->attachedProcess().has_value(), "screen -c opens the process screen");
    check(emu.waitFinished("good"), "spec screen -c program finishes");
    const auto good = emu.registry().findByName("good");
    check(good && !good->printLogs.empty() && good->printLogs.back().message == "Result: 15",
          "spec screen -c program prints Result: 15");
    check(says(emu.run("process-smi"), "MEMORY"), "process-smi on a process screen shows its memory section");
    emu.run("exit");

    // 0x500 = 1280 is outside a 1024-byte process: access violation.
    emu.run(R"x(screen -c faulty 1024 "DECLARE varA 10; WRITE 0x500 varA; PRINT(\"never\")")x");
    check(emu.waitFinished("faulty"), "violating process is shut down");
    emu.run("exit");
    const auto faulty = emu.registry().findByName("faulty");
    check(faulty && faulty->memoryAccessViolationAt && faulty->memoryAccessViolationAddress == 0x500 &&
          faulty->printLogs.empty(), "violation stops the process before later instructions");
    const auto rawResume = emu.run("screen -r faulty");
    check(std::regex_search(rawResume, std::regex(
              "\nProcess faulty shut down due to memory access violation error that occurred at "
              "[0-9]{2}:[0-9]{2}:[0-9]{2}\\. 0x500 invalid\\.\n")),
          "violation message is printed exactly, on one unbroken line");
    const auto resume = squash(rawResume);
    check(std::regex_search(resume, std::regex(
              "Processfaultyshutdownduetomemoryaccessviolationerrorthatoccurredat"
              "[0-9]{2}:[0-9]{2}:[0-9]{2}\\.0x500invalid\\.")),
          "screen -r prints the spec's access violation message");
    check(says(emu.run("screen -r good"), "Process good not found."), "screen -r on a finished process: not found");

    const auto smi = emu.run("process-smi");
    check(says(smi, "PROCESS-SMI V01.00") && says(smi, "CPU-Util") && says(smi, "Memory Usage") &&
          says(smi, "Running processes and memory usage:"), "process-smi shows the summary layout");
    const auto vm = emu.run("vmstat");
    for (const char* label : {"total memory", "used memory", "free memory", "active processes",
                              "inactive processes", "idle cpu ticks", "active cpu ticks",
                              "total cpu ticks", "num paged in", "num paged out"}) {
        check(says(vm, label), std::string("vmstat shows ") + label);
    }
    const auto report = emu.backend->memoryReport();
    check(report && report->usedFrames == 0 && report->pagedIn > 0, "memory is freed after both processes end");
    check(says(emu.run("vmstat extra"), "Usage: vmstat (no arguments)."), "vmstat takes no arguments");
}
} // namespace

int main() {
    testConfig();
    testCommandParsing();
    testMemoryManager();
    testSymbolTableLimit();
    testGeneratorUsesMemory();
    testDemandPagingUnderPressure();
    testConsoleCommands();
    std::error_code ignored;
    fs::remove_all(tempDir(), ignored);
    if (failures) {
        std::cerr << failures << " MO2 check(s) failed.\n";
        return 1;
    }
    std::cout << "All MO2 checks passed.\n";
    return 0;
}
