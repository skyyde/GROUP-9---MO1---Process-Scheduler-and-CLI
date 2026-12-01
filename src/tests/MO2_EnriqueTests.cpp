
#include "Console_Kyla.h"
#include "MemoryManager_Nicos.h"
#include "Scheduler_Enrique.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace csopesy;
namespace fs = std::filesystem;

namespace {
int failures = 0;
int checks = 0;
void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) ++failures;
    std::cout << (ok ? "PASS: " : "FAIL: ") << what << '\n';
}

fs::path tempFile(const std::string& name) { return fs::temp_directory_path() / name; }

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

Config memoryConfig(std::uint64_t overall, std::uint64_t frame) {
    Config config{};
    config.numCpu = 1;
    config.scheduler = SchedulerPolicy::Fcfs;
    config.quantumCycles = 5;
    config.batchProcessFreq = 1;
    config.minIns = 1;
    config.maxIns = 50;
    config.delaysPerExec = 0;
    config.maxOverallMem = overall;
    config.memPerFrame = frame;
    config.minMemPerProc = 64;
    config.maxMemPerProc = overall;
    return config;
}

struct Emulator {
    fs::path configPath = tempFile("csopesy_enrique_config.txt");
    fs::path storePath = tempFile("csopesy_enrique_store.txt");
    std::unique_ptr<Console> console;
    std::unique_ptr<MemoryManager> memory;
    std::unique_ptr<CpuScheduler> scheduler;

    Emulator(std::uint64_t overall, std::uint64_t frame, std::uint64_t cpus = 1,
             const std::string& policy = "fcfs", std::uint64_t quantum = 5) {
        std::ofstream(configPath) << "num-cpu " << cpus << "\nscheduler \"" << policy << "\"\nquantum-cycles "
                                  << quantum << "\nbatch-process-freq 1\nmin-ins 1\nmax-ins 50\ndelays-per-exec 0\n"
                                  << "max-overall-mem " << overall << "\nmem-per-frame " << frame
                                  << "\nmin-mem-per-proc 64\nmax-mem-per-proc " << overall << "\n";
        console = std::make_unique<Console>(configPath.string());
        std::ostringstream out;
        console->executeLine("initialize", out);
        if (!console->isInitialized()) throw std::runtime_error("test config rejected: " + out.str());
        memory = std::make_unique<MemoryManager>(*console->configuration(), storePath.string());
        registry().setMemoryManager(memory.get());
        scheduler = std::make_unique<CpuScheduler>(*console->configuration(), registry(), memory.get());
    }
    ~Emulator() {
        scheduler.reset();
        registry().setMemoryManager(nullptr);
        memory.reset();
        console.reset();
        fs::remove(configPath);
        fs::remove(storePath);
    }
    ProcessRegistry& registry() { return console->processRegistry(); }

    ProcessId add(const std::string& name, std::uint64_t size, const std::string& instructions) {
        const auto program = compileCustomProgram(instructions);
        const auto pid = registry().createProcess(name, program->processProgram(program), size);
        scheduler->admit(pid);
        return pid;
    }
    std::vector<std::string> logs(ProcessId pid) {
        const auto record = registry().findByPid(pid); 
        std::vector<std::string> result;
        for (const auto& entry : record->printLogs) result.push_back(entry.message);
        return result;
    }
};

void testBackingStoreFile() {
    const auto store = tempFile("csopesy_enrique_store_unit.txt");
    {
        MemoryManager memory(memoryConfig(128, 64), store.string()); 
        check(readFile(store).find("Pages stored: 0") != std::string::npos, "[8] file exists and is empty at start");

        memory.allocateProcess(1, 256);
        memory.ensureResident(1, {0});
        memory.write(1, 0x10, 42);
        memory.ensureResident(1, {1});
        memory.ensureResident(1, {2}); 

        const auto text = readFile(store);
        check(text.find("[PID 1 | page 0 | virtual 0x0]") != std::string::npos,
              "[8] the evicted page is in the file immediately");
        check(text.find("0010: 2A 00") != std::string::npos, "[8] its bytes are in the file (42 = 0x2A at 0x10)");
        check(text.find("Pages stored: 1") != std::string::npos, "[8] the header counts stored pages");

        {
            std::fstream edit(store, std::ios::in | std::ios::out | std::ios::binary);
            const auto at = text.find("0010: 2A 00");
            edit.seekp(static_cast<std::streamoff>(at + 6));
            edit.write("63", 2);
        }
        memory.ensureResident(1, {0});
        check(memory.read(1, 0x10) == 0x63, "[8] restoring reads the page back from the file");
        check(readFile(store).find("[PID 1 | page 0") == std::string::npos,
              "[8] a restored page leaves the store (its block is freed)");

        const auto before = readFile(store).size();
        memory.ensureResident(1, {3}); 
        check(readFile(store).size() == before, "[8] freed blocks are reused, so the file does not keep growing");

        memory.freeProcess(1);
        check(readFile(store).find("Pages stored: 0") != std::string::npos &&
              readFile(store).find("[PID 1 ") == std::string::npos, "[8][17] finishing removes its pages from the file");
    }
    fs::remove(store);
}

void testExecutionAndViolations() {
    Emulator emu(256, 64);
    const auto spec = emu.add("spec", 2048,
        "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; "
        "PRINT(\"Result: \" + varC)");
    emu.scheduler->runUntilIdle(100);
    const auto specLogs = emu.logs(spec);
    check(specLogs.size() == 1 && specLogs[0] == "Result: 15", "[16] spec example prints Result: 15");
    check(emu.memory->stats().pageFaults >= 2, "[16] the symbol table and 0x500 pages were faulted in first");
    check(!emu.memory->isAllocated(spec), "[17] memory is freed when the process finishes");

    const auto bad = emu.add("bad", 256, "DECLARE a 1; WRITE 0x100 a; PRINT(\"never\")");
    const auto next = emu.add("next", 64, "PRINT(\"still running\")");
    emu.scheduler->runUntilIdle(50);
    const auto badRecord = emu.registry().findByPid(bad);
    check(badRecord->state == ProcessState::FINISHED && badRecord->memoryAccessViolationAt.has_value() &&
          badRecord->memoryAccessViolationAddress == 0x100, "[18] violation ends the process, keeps time + address");
    check(badRecord->printLogs.empty(), "[18] instructions after the violation never run");
    check(!emu.memory->isAllocated(bad), "[18] the crashed process releases its memory");
    check(emu.logs(next).size() == 1, "[18] the core is freed: the next process runs");
    bool coresFree = true;
    for (const auto& core : emu.scheduler->cores()) coresFree = coresFree && !core.occupied();
    check(coresFree, "[18] no core is left holding the crashed process");

    const auto edge = emu.add("edge", 256, "WRITE 0xFF 1");
    emu.scheduler->runUntilIdle(50);
    check(emu.registry().findByPid(edge)->memoryAccessViolationAddress == 0xFF,
          "[18] a uint16 at the last byte would spill past the end: violation");
}

void testPreemptionRestore() {
    Emulator emu(128, 64, 1, "rr", 1); 
    const auto a = emu.add("procA", 256, "WRITE 0x80 111; SLEEP 0; READ x 0x80; PRINT(\"A=\" + x)");
    const auto b = emu.add("procB", 256, "WRITE 0xC0 222; SLEEP 0; READ y 0xC0; PRINT(\"B=\" + y)");
    emu.scheduler->runUntilIdle(300);
    const auto la = emu.logs(a), lb = emu.logs(b);
    check(la.size() == 1 && la[0] == "A=111" && lb.size() == 1 && lb[0] == "B=222",
          "[17] data survives eviction during preemption and is restored after re-dispatch");
    check(emu.memory->stats().pagedOut > 0, "[17] pages really went to the backing store");
    check(emu.memory->framesInUse() == 0, "[17] every frame is free once both finish");
}

void testPressure() {
    Emulator emu(128, 64, 4); 
    std::vector<ProcessId> pids;
    for (int i = 0; i < 6; ++i) {
        pids.push_back(emu.add("pressure" + std::to_string(i), 1024,
            "DECLARE x " + std::to_string(100 + i) + "; WRITE 0x200 x; WRITE 0x3FE 7; READ y 0x200; READ z 0x3FE; "
            "ADD y y z; PRINT(\"y=\" + y)"));
    }
    emu.scheduler->runUntilIdle(5000);
    bool allCorrect = true;
    for (int i = 0; i < 6; ++i) {
        const auto out = emu.logs(pids[static_cast<std::size_t>(i)]);
        allCorrect = allCorrect && out.size() == 1 && out[0] == "y=" + std::to_string(107 + i);
    }
    check(allCorrect, "[16] six processes on two frames all compute the right value");
    check(emu.memory->framesInUse() == 0, "[17] all memory is free after every process finishes");
    check(readFile(emu.storePath).find("Pages stored: 0") != std::string::npos, "[8] the backing store ends empty");
}

void testCounters() {
    Emulator emu(128, 64, 2);
    emu.add("count", 256, "WRITE 0x00 1; WRITE 0x40 2; WRITE 0x80 3; WRITE 0xC0 4");
    emu.scheduler->runUntilIdle(100);
    const auto stats = emu.memory->stats();
    check(stats.pagedIn == 4 && stats.pagedOut == 2, "[10] 4 pages in and 2 out with 2 frames");
    const auto idle = emu.scheduler->idleCpuTicks(), active = emu.scheduler->activeCpuTicks();
    check(active > 0 && idle > 0 && idle + active == 2 * emu.scheduler->tickCount(),
          "[10] idle + active = total CPU ticks (2 cores per tick; one stayed idle)");
}
} 

int main() {
    testBackingStoreFile();
    testExecutionAndViolations();
    testPreemptionRestore();
    testPressure();
    testCounters();
    std::cout << '\n' << (checks - failures) << " / " << checks << " checks passed\n";
    return failures ? 1 : 0;
}