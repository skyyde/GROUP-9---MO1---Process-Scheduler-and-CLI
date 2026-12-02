# CSOPESY Multitasking OS Emulator (Group 9)

- Pallarca, Cedric
- Cruz, Enrique
- Aguirre, Kyla
- Reyes, Nicos

A command-line OS emulator with a multi-core CPU scheduler (MO1) and a demand-paging
memory manager (MO2). **Entry point:** `main()` is in [`src/main_Kyla.cpp`](src/main_Kyla.cpp).

## Build and run on Windows

1. Install Visual Studio 2022 or Build Tools with **Desktop development with C++**
   (includes CMake and Ninja).
2. Open **x64 Native Tools Command Prompt for VS** and go to the project folder (the one
   with `CMakeLists.txt` and `config.txt`):

   ```bat
   cd /d "C:\path\to\GROUP-9---MO1---Process-Scheduler-and-CLI"
   ```

3. Build and run. **Use Release for demos and the quiz**: Debug builds run 3-4x slower
   while `scheduler-start` is generating processes.

   ```bat
   cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
   cmake --build build-release
   .\build-release\csopesy.exe
   ```

   For debugging, use `-DCMAKE_BUILD_TYPE=Debug` and a separate folder such as `build-run`.
   After editing code, run `cmake --build build-release` again.

Run the program from the project folder: `initialize` reads `config.txt` from the current
folder, and the program writes `csopesy-log.txt` and `csopesy-backing-store.txt` there.
Changing `config.txt` only needs a restart, never a rebuild.

MinGW GCC also works (`-DCMAKE_CXX_COMPILER=g++`), but GCC's linker fails if the
compiler is installed in a folder whose path contains a space.

## config.txt

One `key value` pair per line, separated by spaces. All 11 settings are required.

| Setting | Range | Meaning |
|---|---|---|
| `num-cpu` | 1 - 128 | Number of CPU cores. |
| `scheduler` | `"fcfs"` or `"rr"` | Scheduling algorithm (quotes optional). |
| `quantum-cycles` | 1 - 2^32 | Round Robin time slice in CPU cycles. Ignored by FCFS. |
| `batch-process-freq` | 1 - 2^32 | `scheduler-start` creates one process every N CPU cycles. |
| `min-ins` | 1 - 2^32 | Minimum instructions per generated process. |
| `max-ins` | 1 - 2^32 | Maximum instructions per generated process (>= `min-ins`). |
| `delays-per-exec` | 0 - 2^32 | Busy-wait cycles between instructions. The process keeps its core. 0 = one instruction per cycle. |
| `max-overall-mem` | 2^6 - 2^16, power of 2 | Physical memory in bytes. |
| `mem-per-frame` | 2^6 - 2^16, power of 2 | Frame size = page size in bytes. Frames = `max-overall-mem` / `mem-per-frame`. |
| `min-mem-per-proc` | 2^6 - 2^16, power of 2 | Smallest memory for a `scheduler-start` process. |
| `max-mem-per-proc` | 2^6 - 2^16, power of 2 | Largest memory for a `scheduler-start` process (>= `min-mem-per-proc`). May exceed `max-overall-mem`: pages are loaded on demand. |

Example (`config.txt` in this repo):

```text
num-cpu 4
scheduler "rr"
quantum-cycles 5
batch-process-freq 1
min-ins 1000
max-ins 2000
delays-per-exec 0
max-overall-mem 16384
mem-per-frame 256
min-mem-per-proc 64
max-mem-per-proc 4096
```

An invalid or missing setting makes `initialize` fail with a message naming the setting,
and the emulator stays uninitialized.

## Commands

Only `initialize` and `exit` work until `initialize` succeeds.

### Main menu (`root:\>`)

| Command | What it does |
|---|---|
| `initialize` | Reads `config.txt` and starts the CPU scheduler. A second `initialize` is ignored. |
| `screen -s <name> <mem_size>` | Creates a process with a generated program and `mem_size` bytes of memory, then opens its screen. |
| `screen -c <name> <mem_size> "<instructions>"` | Creates a process that runs your 1-50 `;`-separated instructions, then opens its screen. `<mem_size>` may be left out; `max-mem-per-proc` is used. |
| `screen -r <name>` | Reopens an unfinished process's screen. |
| `screen -ls` | CPU utilization, used/available cores, unfinished and finished processes. |
| `scheduler-start` | Starts generating processes `p01`, `p02`, ... every `batch-process-freq` cycles. |
| `scheduler-stop` | Stops generating processes. Existing processes keep running. |
| `report-util` | Saves the `screen -ls` report to `csopesy-log.txt` (replacing the file). |
| `process-smi` | Memory summary: CPU-Util, memory usage and utilization, and each process holding memory. |
| `vmstat` | Total/used/free memory, active/inactive processes, idle/active/total CPU ticks, pages paged in/out. |
| `exit` | Quits the emulator. |

`<mem_size>` must be a power of 2 from 64 to 65536 bytes; anything else prints
`invalid memory allocation`. A `screen -c` with fewer than 1 or more than 50 instructions,
or without the quoted instruction list, prints `invalid command`.

`screen -r` messages:
- Missing or finished process: `Process <name> not found.`
- Process stopped by an access violation:
  `Process <name> shut down due to memory access violation error that occurred at <HH:MM:SS>. <0xADDRESS> invalid.`

### Process screen (`<name>:\>`)

| Command | What it does |
|---|---|
| `process-smi` | Refreshes the process's details: PID, state, current line and instruction counts, memory size and resident pages, and PRINT logs with timestamp and core. Shows `Finished!` when done. |
| `exit` | Returns to the main menu. The process keeps running. |

## Instructions (`screen -c` and test programs)

Both `NAME(a, b)` and the space form `NAME a b` are accepted, except PRINT and FOR,
which need parentheses. Variables are uint16 (0-65535); results are clamped.

| Instruction | Example | Effect |
|---|---|---|
| `PRINT` | `PRINT()`, `PRINT("Result: " + x)` | Logs a message; `PRINT()` logs `Hello world from <name>!`. |
| `DECLARE` | `DECLARE x 10` | Creates a variable. |
| `ADD` / `SUBTRACT` | `ADD x x 5`, `SUBTRACT y x z` | `x = x + 5`. Undeclared variables start at 0. |
| `SLEEP` | `SLEEP 10` | Gives up the core for 0-255 ticks. |
| `FOR` | `FOR([PRINT(), ADD x x 1], 3)` | Repeats a block; up to 3 nested levels. |
| `READ` | `READ x 0x500` | Reads a uint16 from memory (uninitialized memory reads 0). |
| `WRITE` | `WRITE 0x500 x` | Writes a uint16 (variable or number) to memory. |

Inside the quoted list, escape quotes as `\"`, exactly like the spec's example.

## Memory model

- **Address space:** a process's addresses are `0x0` to `mem_size - 1`. Each uint16 uses 2
  bytes, little-endian. Bytes `0x00-0x3F` are the 64-byte symbol table, which holds at most
  32 variables; further declarations are ignored.
- **Access violations:** a READ/WRITE whose 2 bytes don't fit in the address space shuts the
  process down, frees its core and memory, and records the time and address for `screen -r`.
- **Demand paging:** pages are `mem-per-frame` bytes. A process gets its page table on its
  first CPU dispatch. Before an instruction runs, its pages (the symbol table and any
  READ/WRITE address) are brought into free frames. With no free frame, the oldest page
  (FIFO) is evicted to the backing store.
- **Backing store:** `csopesy-backing-store.txt` is created at `initialize` and can be opened
  at any time. It lists every evicted page as `[PID n | page p | virtual 0x...]` followed by
  hex rows.
- **Cleanup:** a finished process releases its frames and backing-store pages.

## Demonstration walkthrough

With the repo's `config.txt`:

```text
initialize
screen -s p1 63
screen -s demo 256
process-smi
exit
screen -c good 2048 "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)"
process-smi
exit
screen -c bad 1024 "DECLARE varA 10; WRITE 0x500 varA"
exit
screen -r bad
screen -r good
scheduler-start
screen -ls
process-smi
vmstat
scheduler-stop
report-util
exit
```

Expected:
- `screen -s p1 63` prints `invalid memory allocation`.
- The process screen for `good` shows `Result: 15` (re-run `process-smi` if it was still running).
- `screen -r bad` prints the access-violation message with `0x500 invalid.`
- `screen -r good` prints `Process good not found.` because it has finished.
- `report-util` writes `csopesy-log.txt`.

To see paging, set `max-overall-mem 1024` and `mem-per-frame 64`, restart, run
`scheduler-start`, wait a few seconds, then run `vmstat` (`num paged out` grows) and open
`csopesy-backing-store.txt`.

## Tests

```bat
cd build-release
ctest --output-on-failure
```

Five test programs: `phase34_tests`, `report_ced_tests`, `phase8_ced_tests`,
`mo2_kyla_tests`, `mo2_enrique_tests`.

Black-box checks against the spec, run from Git Bash in the project folder:

```bash
bash scripts/e2e_blackbox.sh build-release/csopesy.exe e2e-work
```
