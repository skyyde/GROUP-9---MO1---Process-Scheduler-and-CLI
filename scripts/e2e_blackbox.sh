#!/usr/bin/env bash
# Black-box end-to-end checks for the CSOPESY emulator (MO1 + MO2 spec).
# Drives a built csopesy.exe through stdin with fresh configs in a work folder,
# then checks console output, csopesy-log.txt and csopesy-backing-store.txt.
#
# Usage (Git Bash):  bash scripts/e2e_blackbox.sh build-release/csopesy.exe e2e-work
# Takes about 1-2 minutes. Exits non-zero if any check fails.
EXE="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; WORK="$2"
[ -x "$EXE" ] && [ -n "$WORK" ] || { echo "usage: $0 <csopesy.exe> <work-dir>"; exit 2; }
rm -rf "$WORK"; mkdir -p "$WORK"; WORK="$(cd "$WORK" && pwd)"
PASS=0; FAIL=0; FAILED=()

squash() { tr -d ' \n\r|+=-' ; }   # drop box drawing so wrapped lines match
ok()   { PASS=$((PASS+1)); echo "  PASS  $1"; }
bad()  { FAIL=$((FAIL+1)); FAILED+=("$1"); echo "  FAIL  $1"; }
expect()    { if squash < "$OUT" | grep -qF -- "$(printf '%s' "$2" | squash)"; then ok "$1"; else bad "$1"; fi; }
expect_no() { if squash < "$OUT" | grep -qF -- "$(printf '%s' "$2" | squash)"; then bad "$1"; else ok "$1"; fi; }
expect_re() { if squash < "$OUT" | grep -qE -- "$2"; then ok "$1"; else bad "$1"; fi; }

# config <dir> key=value... (defaults below, overridden by args)
config() {
  local dir="$1"; shift; mkdir -p "$dir"
  declare -A c=([num-cpu]=4 [scheduler]='"rr"' [quantum-cycles]=5 [batch-process-freq]=1
    [min-ins]=100 [max-ins]=200 [delays-per-exec]=0 [max-overall-mem]=16384
    [mem-per-frame]=256 [min-mem-per-proc]=64 [max-mem-per-proc]=4096)
  for kv in "$@"; do c[${kv%%=*}]="${kv#*=}"; done
  : > "$dir/config.txt"
  for k in num-cpu scheduler quantum-cycles batch-process-freq min-ins max-ins delays-per-exec \
           max-overall-mem mem-per-frame min-mem-per-proc max-mem-per-proc; do
    [ "${c[$k]}" = "-" ] || echo "$k ${c[$k]}" >> "$dir/config.txt"
  done
}
# run <dir> <script-file>: lines "sleep N" pause; every other line is typed.
run() {
  local dir="$1" script="$2"; OUT="$dir/out.txt"
  ( cd "$dir" && while IFS= read -r line; do
      case "$line" in sleep\ *) sleep "${line#sleep }";; *) printf '%s\n' "$line";; esac
    done < "$script" | timeout 120 "$EXE" > out.txt 2>&1 )
}
script() { printf '%s\n' "$@" > "$WORK/s.txt"; echo "$WORK/s.txt"; }

echo "== MO1: initialization and command gating"
D="$WORK/init"; config "$D"
run "$D" "$(script 'screen -ls' 'scheduler-start' 'report-util' 'process-smi' 'vmstat' 'screen -s a 256' 'exit')"
expect "commands before initialize are rejected" "Please initialize the emulator first."
expect_no "nothing runs before initialize" "CPU UTILIZATION REPORT"
expect "exit works before initialize" "Exiting CSOPESY Emulator"
run "$D" "$(script 'initialize' 'initialize' 'foo' 'screen' '' 'exit')"
expect "initialize succeeds" "CSOPESY emulator initialized."
expect "second initialize does not start a second scheduler" "already initialized"
expect "unknown command reports an error" "Unknown command 'foo'."
expect "malformed screen command reports usage" "Usage: screen -s"

D="$WORK/badcfg"; config "$D" num-cpu=0
run "$D" "$(script 'initialize' 'screen -ls' 'exit')"
expect "num-cpu 0 rejected" "num-cpu"
expect "failed initialize leaves emulator uninitialized" "Please initialize the emulator first."
config "$D" num-cpu=129; run "$D" "$(script initialize exit)"; expect "num-cpu 129 rejected" "num-cpu"
config "$D" scheduler='"sjf"'; run "$D" "$(script initialize exit)"; expect "unknown scheduler rejected" "scheduler"
config "$D" quantum-cycles=0; run "$D" "$(script initialize exit)"; expect "quantum-cycles 0 rejected" "quantum-cycles"
config "$D" min-ins=10 max-ins=5; run "$D" "$(script initialize exit)"; expect "min-ins > max-ins rejected" "min-ins"
config "$D" delays-per-exec=-1; run "$D" "$(script initialize exit)"; expect "negative delay rejected" "delays-per-exec"
config "$D" max-overall-mem=100; run "$D" "$(script initialize exit)"; expect "non power-of-2 memory rejected" "max-overall-mem"
config "$D" mem-per-frame=32; run "$D" "$(script initialize exit)"; expect "mem-per-frame below 2^6 rejected" "mem-per-frame"
config "$D" max-overall-mem=131072; run "$D" "$(script initialize exit)"; expect "memory above 2^16 rejected" "max-overall-mem"
config "$D" min-mem-per-proc=4096 max-mem-per-proc=64; run "$D" "$(script initialize exit)"; expect "min-mem > max-mem rejected" "min-mem-per-proc"
config "$D" max-mem-per-proc=-; run "$D" "$(script initialize exit)"; expect "missing setting rejected" "max-mem-per-proc"
config "$D" scheduler=fcfs quantum-cycles=4294967296 batch-process-freq=4294967296 min-ins=1 max-ins=4294967296 delays-per-exec=4294967296
run "$D" "$(script initialize exit)"; expect "upper bounds 2^32 accepted (quoted or bare scheduler)" "CSOPESY emulator initialized."
config "$D" max-overall-mem=1024 mem-per-frame=64 min-mem-per-proc=64 max-mem-per-proc=4096
run "$D" "$(script initialize exit)"; expect "process memory may exceed physical memory (virtual memory)" "CSOPESY emulator initialized."

echo "== MO1: screens, process-smi, PRINT logs"
D="$WORK/screens"; config "$D" num-cpu=1 scheduler='"fcfs"'
run "$D" "$(script initialize \
  'screen -c pr 256 "PRINT(); DECLARE x 7; PRINT(\"x = \" + x); SLEEP 2; PRINT(\"after sleep\")"' \
  'sleep 1' 'process-smi' 'scheduler-start' 'exit' 'screen -r pr' 'screen -r nobody' 'screen -s pr 256' \
  'screen -s long 64' 'exit' 'screen -r long' 'process-smi' 'exit' 'exit')"
expect "screen -c opens the process screen" "Created process pr."
expect "default PRINT message" "Hello world from pr!"
expect "PRINT with a variable" "x = 7"
expect "PRINT after SLEEP" "after sleep"
expect_re "PRINT logs show timestamp and core" "\[20[0-9]{2}[0-9:]+\]Core0:Hellowo"
expect "process-smi shows the process name" "Process Name : pr"
expect "process-smi shows total instructions" "Total Instructions : 5"
expect "finished process shows Finished!" "Finished!"
expect "process screen rejects main-menu commands" "Process screen accepts only process-smi or exit."
expect "screen -r on finished process: not found" "Process pr not found."
expect "screen -r on missing process: not found" "Process nobody not found."
expect "duplicate process name rejected" "Process name is already registered."
expect "screen -r reattaches an unfinished process" "Process Name : long"

echo "== MO1: scheduler-start / scheduler-stop / screen -ls / report-util"
D="$WORK/gen"; config "$D" num-cpu=2 min-ins=200 max-ins=300 batch-process-freq=5
run "$D" "$(script initialize scheduler-start scheduler-start 'sleep 1' scheduler-stop scheduler-stop \
  'screen -ls' 'report-util' 'screen -r p01' 'exit' 'sleep 1' 'screen -ls' 'exit')"
expect "scheduler-start enables generation" "Automatic generation enabled."
expect "repeated scheduler-start is refused" "Automatic generation is already enabled."
expect "scheduler-stop disables generation" "Automatic generation stopped."
expect "repeated scheduler-stop is refused" "Automatic generation is already stopped."
expect "generated names start at p01" "p01"
expect "screen -ls shows utilization" "CPU Utilization"
expect "screen -ls shows used/available cores" "Available Cores"
expect "screen -ls has unfinished section" "UNFINISHED PROCESSES"
expect "screen -ls has finished section" "FINISHED PROCESSES"
expect "report-util confirms the save" "Utilization report saved to csopesy-log.txt."
if grep -q "CSOPESY CPU UTILIZATION REPORT" "$D/csopesy-log.txt" && grep -q "p01" "$D/csopesy-log.txt"; then ok "csopesy-log.txt holds the report with processes"; else bad "csopesy-log.txt holds the report with processes"; fi
before=$(grep -c '^p[0-9]' "$D/csopesy-log.txt")
run "$D" "$(script initialize 'screen -s solo 64' exit report-util exit)"
if grep -q "solo" "$D/csopesy-log.txt" && ! grep -q "^p01" "$D/csopesy-log.txt"; then ok "report-util replaces the file with a fresh report"; else bad "report-util replaces the file with a fresh report"; fi

D="$WORK/util"; config "$D" num-cpu=2 scheduler='"fcfs"' min-ins=100000 max-ins=100000 delays-per-exec=0
loop='FOR([ADD x x 1], 5000)'
run "$D" "$(script initialize 'screen -ls' "screen -c u1 64 \"$loop\"" exit 'sleep 0.3' 'screen -ls' "screen -c u2 64 \"$loop\"" exit 'sleep 0.3' 'screen -ls' "screen -c u3 64 \"$loop\"" exit 'sleep 0.3' 'screen -ls' exit)"
expect "0% utilization with no processes" "CPU Utilization : [--------------------] 0.00%"
expect "50% utilization with 1 of 2 cores" "50.00%"
expect "100% utilization with 2 of 2 cores" "100.00%"
expect "FCFS keeps the 3rd process waiting (READY)" "u3 | READY"

echo "== MO2: memory commands and errors"
D="$WORK/mem"; config "$D"
run "$D" "$(script initialize 'screen -s a1 63' 'screen -s a2 100' 'screen -s a3 131072' 'screen -s a4 abc' 'screen -s a5 32' \
  'screen -s ok64 64' exit 'screen -s ok65536 65536' exit \
  'screen -c c0 256 ""' 'screen -c c1 256 DECLARE x 1' \
  "screen -c c51 256 \"$(for i in $(seq 51); do printf 'DECLARE x 1; '; done | sed 's/; $//')\"" \
  "screen -c c50 256 \"$(for i in $(seq 50); do printf 'DECLARE x 1; '; done | sed 's/; $//')\"" exit \
  'screen -c cm 100 "DECLARE x 1"' exit)"
expect "63 -> invalid memory allocation" "invalid memory allocation"
n=$(squash < "$OUT" | grep -o "invalidmemoryallocation" | wc -l)
[ "$n" -ge 6 ] && ok "all bad sizes (63,100,131072,abc,32, screen -c 100) rejected ($n)" || bad "all bad sizes rejected (got $n)"
expect "64 bytes accepted" "Created process ok64."
expect "65536 bytes accepted" "Created process ok65536."
n=$(squash < "$OUT" | grep -o "invalidcommand" | wc -l)
[ "$n" -ge 3 ] && ok "screen -c with 0 / unquoted / 51 instructions -> invalid command ($n)" || bad "screen -c invalid command cases (got $n)"
expect "screen -c with 50 instructions accepted" "Created process c50."

echo "== MO2: spec READ/WRITE examples"
D="$WORK/rw"; config "$D" num-cpu=1
run "$D" "$(script initialize \
  'screen -c rw 16384 "READ my_var 0x1000; PRINT(\"my_var=\" + my_var); WRITE 0x2000 42; READ my_var_2 0x2000; PRINT(\"my_var_2=\" + my_var_2); WRITE 0x10 70000; READ big 0x10; PRINT(\"big=\" + big)"' \
  'sleep 1' process-smi exit \
  'screen -c process2 2048 "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)"' \
  'sleep 1' process-smi exit exit)"
expect "READ of uninitialized 0x1000 returns 0" "my_var=0"
expect "WRITE 0x2000 42 then READ returns 42" "my_var_2=42"
expect "WRITE clamps to uint16" "big=65535"
expect "spec screen -c sample prints Result: 15" "Result: 15"

echo "== MO2: spec sample without a memory size"
run "$D" "$(script initialize \
  'screen -c sample "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)"' \
  'sleep 1' process-smi exit exit)"
expect "spec's literal screen -c sample (no size) runs and prints Result: 15" "Result: 15"

echo "== MO2: symbol table limit"
decl=$(for i in $(seq 33); do printf 'DECLARE v%s %s; ' "$i" "$i"; done)
run "$D" "$(script initialize "screen -c sym 256 \"${decl}PRINT(\\\"v32=\\\" + v32); PRINT(\\\"v33=\\\" + v33)\"" 'sleep 1' process-smi exit exit)"
expect "32nd variable is stored" "v32=32"
expect "33rd declaration is ignored (reads 0)" "v33=0"

echo "== MO2: access violations"
run "$D" "$(script initialize 'screen -c bad 1024 "DECLARE varA 10; WRITE 0x500 varA; PRINT(\"never\")"' 'sleep 1' process-smi exit 'screen -r bad' \
  'screen -c edge 256 "WRITE 0xFE 1; READ x 0xFF"' 'sleep 1' exit 'screen -r edge' exit)"
expect_re "screen -r prints the spec violation message" "Processbadshutdownduetomemoryaccessviolationerrorthatoccurredat[0-9]{2}:[0-9]{2}:[0-9]{2}\.0x500invalid\."
expect_no "no instruction runs after a violation" "never"
expect "last valid uint16 (0xFE in 256 B) is allowed, 0xFF crosses the end" "0xFF invalid."

echo "== MO2: process-smi, vmstat, demand paging, backing store"
D="$WORK/paging"; config "$D" num-cpu=4 max-overall-mem=512 mem-per-frame=64 min-mem-per-proc=256 max-mem-per-proc=1024 min-ins=300 max-ins=500
prog='WRITE 0x40 11; WRITE 0x100 22; WRITE 0x200 33; WRITE 0x300 44; READ a 0x40; READ b 0x100; READ c 0x200; READ d 0x300; ADD s a b; ADD s s c; ADD s s d; PRINT(\"sum=\" + s); SLEEP 255; SLEEP 255; SLEEP 255'
lines=(initialize)
[ -f "$D/csopesy-backing-store.txt" ] && rm "$D/csopesy-backing-store.txt"
for i in 1 2 3 4 5 6; do lines+=("screen -c pg$i 1024 \"$prog\"" exit); done
lines+=(scheduler-start 'sleep 3')
for i in 1 2 3 4 5 6; do lines+=("screen -r pg$i" process-smi exit); done
lines+=(process-smi vmstat scheduler-stop exit)
run "$D" "$(script "${lines[@]}")"
expect "process-smi header" "PROCESS-SMI V01.00"
expect "process-smi CPU-Util" "CPU-Util"
expect "process-smi memory usage" "Memory Usage"
expect "process-smi lists processes" "Running processes and memory usage:"
for l in "total memory" "used memory" "free memory" "idle cpu ticks" "active cpu ticks" "total cpu ticks" "num paged in" "num paged out"; do expect "vmstat: $l" "$l"; done
paged_out=$(grep "num paged out" "$OUT" | tr -dc '0-9 ' | awk '{print $1}')
[ "${paged_out:-0}" -gt 0 ] && ok "memory pressure pages out ($paged_out pages)" || bad "memory pressure pages out (got ${paged_out:-none})"
idle=$(grep "idle cpu ticks" "$OUT" | tr -dc '0-9'); act=$(grep "active cpu ticks" "$OUT" | tr -dc '0-9'); tot=$(grep "total cpu ticks" "$OUT" | tr -dc '0-9')
[ $((idle+act)) -eq "$tot" ] && ok "idle + active = total cpu ticks" || bad "idle + active = total ($idle+$act vs $tot)"
used=$(grep "used memory" "$OUT" | tr -dc '0-9'); free=$(grep "free memory" "$OUT" | tr -dc '0-9'); totm=$(grep "total memory" "$OUT" | tr -dc '0-9')
[ $((used+free)) -eq "$totm" ] && [ "$totm" -eq 512 ] && ok "used + free = total memory (512)" || bad "used + free = total ($used+$free vs $totm)"
n=$(squash < "$OUT" | grep -o "sum110" | wc -l)
[ "$n" -ge 6 ] && ok "all 6 paged processes read back correct data under eviction ($n)" || bad "paged processes read correct data (got $n of 6)"
if [ -f "$D/csopesy-backing-store.txt" ] && grep -q "CSOPESY backing store" "$D/csopesy-backing-store.txt"; then ok "csopesy-backing-store.txt exists and is readable"; else bad "csopesy-backing-store.txt exists"; fi
if grep -qE "^\[PID [0-9]+ \| page [0-9]+" "$D/csopesy-backing-store.txt" || grep -q "free block" "$D/csopesy-backing-store.txt"; then ok "backing store held evicted pages"; else bad "backing store held evicted pages"; fi
viol=$(squash < "$OUT" | grep -o "shutdownduetomemoryaccessviolation" | wc -l)
[ "$viol" -eq 0 ] && ok "scheduler-start processes with READ/WRITE never violate" || bad "generated processes violated ($viol)"

D="$WORK/idle"; config "$D" num-cpu=2 max-overall-mem=1024 mem-per-frame=64
run "$D" "$(script initialize 'screen -c t 512 "WRITE 0x100 5; READ a 0x100"' exit 'sleep 1' process-smi vmstat exit)"
expect "memory is released when processes finish (0 B used)" "Memory Usage : 0 B / 1024 B"
expect "page-in counter counts demand loads" "num paged in"

echo "== MO1/MO2: delays-per-exec busy wait keeps the core"
D="$WORK/delay"; config "$D" num-cpu=1 scheduler='"fcfs"' delays-per-exec=1000
run "$D" "$(script initialize 'screen -c slow 256 "PRINT(\"a\"); PRINT(\"b\")"' exit 'sleep 0.5' 'screen -ls' exit)"
expect "busy-waiting process stays RUNNING on its core" "slow | RUNNING | 0"

echo
echo "RESULT: $PASS passed, $FAIL failed"
for f in "${FAILED[@]}"; do echo "  - $f"; done
[ "$FAIL" -eq 0 ]
