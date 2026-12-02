CSOPESY Multitasking OS Emulator - Group 9

Members:
  Pallarca, Cedric
  Cruz, Enrique
  Aguirre, Kyla
  Reyes, Nicos

Entry point: main() is in src/main_Kyla.cpp

BUILD (Windows, Visual Studio 2022 or Build Tools with "Desktop development with C++")
  Open "x64 Native Tools Command Prompt for VS", go to this folder, then:

    cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build-release

  Use Release for demos and the quiz; Debug runs 3-4x slower under scheduler-start.

RUN
  From this folder (initialize reads config.txt from the current folder):

    .\build-release\csopesy.exe

  Edit config.txt and restart to change settings; no rebuild is needed.
  Output files: csopesy-log.txt (report-util), csopesy-backing-store.txt (paging).

CONFIG.TXT (all 11 required, "key value" per line)
  num-cpu             1-128
  scheduler           "fcfs" or "rr"
  quantum-cycles      1-2^32   (RR time slice)
  batch-process-freq  1-2^32   (scheduler-start makes a process every N cycles)
  min-ins / max-ins   1-2^32   (instructions per generated process, min <= max)
  delays-per-exec     0-2^32   (busy-wait cycles between instructions)
  max-overall-mem     64-65536, power of 2 (physical memory, bytes)
  mem-per-frame       64-65536, power of 2 (frame = page size)
  min-mem-per-proc    64-65536, power of 2 (scheduler-start process memory range)
  max-mem-per-proc    64-65536, power of 2

COMMANDS (main menu; only initialize and exit work before initialize)
  initialize
  screen -s <name> <mem_size>                  mem_size: power of 2, 64-65536
  screen -c <name> <mem_size> "<instructions>" 1-50 instructions separated by ;
                                               (mem_size optional: max-mem-per-proc)
  screen -r <name>
  screen -ls
  scheduler-start
  scheduler-stop
  report-util
  process-smi                                  memory summary
  vmstat                                       memory, CPU ticks, paging counters
  exit

  Inside a process screen: process-smi, exit

INSTRUCTIONS
  PRINT()  PRINT("text" + var)  DECLARE x 10  ADD x x 5  SUBTRACT y x 1
  SLEEP 10  FOR([PRINT(), ADD x x 1], 3)  READ x 0x500  WRITE 0x500 x

EXAMPLE
  initialize
  screen -c good 2048 "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)"
  process-smi        (log shows Result: 15)
  exit
  screen -c bad 1024 "DECLARE varA 10; WRITE 0x500 varA"
  exit
  screen -r bad      (Process bad shut down due to memory access violation error that occurred at HH:MM:SS. 0x500 invalid.)
  vmstat
  exit

More detail: README.md
