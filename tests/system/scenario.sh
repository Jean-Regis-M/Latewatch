#!/bin/sh
# SPDX-License-Identifier: MIT
#
# End-to-end scenario, run ON the QNX target as root:
#   sh scenario.sh /path/to/bin_dir
# Starts latewatchd (which launches lw_demo), injects each fault by signal,
# and checks that the expected rung of the escalation ladder fired.
# Exit status 0 only if every check passes.

BIN=${1:-/tmp/lw}
LOG=/tmp/latewatchd.log
# Separate file: the daemon writes LOG through a non-append descriptor and
# would overwrite lines other processes append to it.
ROGUE_LOG=/tmp/lw_rogue.log
STATUS=/dev/latewatch/status
pass=0
fail=0

check() { # description, grep pattern, file
    if grep -q -- "$2" "$3"; then
        echo "PASS  $1"; pass=$((pass + 1))
    else
        echo "FAIL  $1  (no match for: $2)"; fail=$((fail + 1))
    fi
}

demo_pid() {
    awk '$2 == "demo-plant" { print $3 }' "$STATUS"
}

signal_demo() { # signal name
    p=$(demo_pid)
    if [ -n "$p" ] && [ "$p" -gt 0 ]; then kill -s "$1" "$p"; fi
}

snapshot() { # label
    echo "----- $1"
    cat "$STATUS"
}

# With a security policy, start the daemon under its type, e.g.
#   LWD_PREFIX="on -T latewatchd_t" sh scenario.sh /tmp/lw
LWD_PREFIX=${LWD_PREFIX:-}

BB_DIR=/tmp/latewatch
BB_LOG=/tmp/lw_blackbox.log
# BB_PREFIX starts the recorder under its security type, e.g. "on -T lw_blackbox_t"
BB_PREFIX=${BB_PREFIX:-}

last_incident() {
    awk '{ for (i = 1; i < NF; i++) if ($i == "last-incident") print $(i + 1) }' "$STATUS"
}

incident_file() { # number
    printf "%s/incident-%03d.txt" "$BB_DIR" "$1"
}

uname -a
rm -rf "$BB_DIR"
$BB_PREFIX "$BIN/lw_blackbox" -d "$BB_DIR" > "$BB_LOG" 2>&1 &
BB=$!
sleep 1
$LWD_PREFIX "$BIN/latewatchd" -p 40 -t 1000 -s "demo-plant=$BIN/lw_demo" > "$LOG" 2>&1 &
LWD=$!
sleep 2
snapshot "steady state"
check "daemon ready" "latewatchd: ready" "$LOG"
check "demo registered" "registered demo-plant as task 0" "$LOG"
check "status file served by resource manager" "demo-plant" "$STATUS"

echo "===== S: forged pulses from a connection that does not own the task"
"$BIN/lw_rogue" forge 10 > "$ROGUE_LOG" 2>&1
sleep 1
check "all 10 forged pulses rejected by scoid ownership check" "rejected-pulses 10" "$STATUS"
if awk '$2 == "demo-plant" && $7 == 0 { found = 1 } END { exit !found }' "$STATUS"; then
    echo "PASS  real task unaffected by forgery (still registered, never restarted)"; pass=$((pass + 1))
else
    echo "FAIL  real task unaffected by forgery"; fail=$((fail + 1))
fi

echo "===== R: registration attempt from a process type without latewatch:register"
# EXPECT_REGISTER=deny under the security policy (we run as user_root_t);
# without a policy libsecpol allows root, so the default is allow.
EXPECT_REGISTER=${EXPECT_REGISTER:-allow}
"$BIN/lw_rogue" register >> "$ROGUE_LOG" 2>&1
cat "$ROGUE_LOG"
if [ "$EXPECT_REGISTER" = deny ]; then
    check "policy refused registration (EPERM)" "lw_rogue: registration refused: Operation not permitted" "$ROGUE_LOG"
    check "daemon logged the denial" "secpol DENIED registration" "$LOG"
    check "status counts the denial" "denied-registrations 1" "$STATUS"
else
    check "registration allowed for root without a policy" "lw_rogue: registration ACCEPTED" "$ROGUE_LOG"
fi

# Ladder configured by lw_demo: degrade at 3 strikes, restart at 6,
# withhold the watchdog at 12. The stall runs first, while strikes are low,
# so supervision is never paused for a restart when the alive window lapses.

echo "===== C: 300 ms stall (silent task)"
signal_demo TTIN
sleep 3
check "silent task caught by timer tick (deadline)" "demo-plant deadline cp 2->2" "$LOG"
check "silent task caught by alive supervision" "demo-plant alive" "$LOG"
check "black box recorder running" "lw_blackbox: recording" "$BB_LOG"
n=$(last_incident)
f=$(incident_file "${n:-0}")
echo "----- black box incident $n"; cat "$f" 2>&1
check "stall incident frozen and analysed" "verdict:" "$f"
check "black box blames blocking (sleep), not CPU" "verdict: BLOCKED.*NANOSLEEP" "$f"

echo "===== B: skipped step (sequence error)"
signal_demo HUP
sleep 2
check "skipped compute caught as sequence error" "demo-plant sequence cp 0->2" "$LOG"

echo "===== H: higher-priority CPU hog starves the plant (interference)"
sleep 1
"$BIN/lw_rogue" hog 150 30 >> "$ROGUE_LOG" 2>&1
sleep 2
n=$(last_incident)
f=$(incident_file "${n:-0}")
echo "----- black box incident $n"; cat "$f" 2>&1
check "starved plant detected (deadline)" "demo-plant deadline" "$LOG"
check "black box diagnoses interference" "verdict: INTERFERENCE" "$f"
check "black box names the hog as the CPU holder" "lw_rogue" "$f"
check "supervisor kept running above the hog" "latewatchd: black box froze incident $n" "$LOG"
sleep 1

echo "===== A: compute overrun burst (8 cycles of +15 ms)"
signal_demo USR2
sleep 3
snapshot "after overrun"
# The tick usually fires first (cp 1->1, as soon as the limit passes);
# a late report from the task would log cp 1->2. Either proves detection.
check "overrun detected as deadline miss in the compute step" "demo-plant deadline cp 1->" "$LOG"
check "third strike degrades the task" "strikes 3 -> degrade" "$LOG"
check "task received degrade request" "requested DEGRADED mode" "$LOG"
check "sixth strike restarts the task" "strikes 6 -> restart" "$LOG"
check "killed task was respawned" "exited (signal 9); respawning" "$LOG"
check "restarted task re-registered, strikes kept" "re-registered as pid" "$LOG"
n=$(last_incident)
f=$(incident_file "${n:-0}")
echo "----- black box incident $n"; cat "$f" 2>&1
check "black box diagnoses the overrun as the task's own computation" "verdict: SELF OVERRUN" "$f"

echo "===== D: repeated failures after restarts escalate to watchdog withhold"
for i in 1 2 3 4 5 6 7; do
    signal_demo USR2
    sleep 1
done
snapshot "after repeated failures"
check "strikes persisted across restarts to the final rung" "strikes 12 -> withhold-watchdog" "$LOG"
check "watchdog kicks withheld" "WATCHDOG KICKS WITHHELD" "$LOG"
check "status file reports withheld watchdog" "watchdog WITHHELD" "$STATUS"
check "no further pulses rejected beyond the forged ones" "rejected-pulses 10" "$STATUS"

echo "===== Shutdown: SIGTERM must stop the daemon and every task it launched"
p=$(demo_pid)
kill "$LWD"
sleep 1
check "daemon stopped its launched task on SIGTERM" "shutdown: stopped demo-plant" "$LOG"
check "daemon shut down cleanly" "shutdown complete" "$LOG"
if [ -n "$p" ] && kill -0 "$p" 2>/dev/null; then
    echo "FAIL  demo pid $p still alive after daemon shutdown"; fail=$((fail + 1))
    kill -s KILL "$p" 2>/dev/null
else
    echo "PASS  no task left running after shutdown"; pass=$((pass + 1))
fi

kill "$BB" 2>/dev/null
sleep 1
check "black box stopped cleanly" "lw_blackbox: stopped" "$BB_LOG"

echo "----- daemon log"
cat "$LOG"
echo "----- black box log"
cat "$BB_LOG"
echo "===== RESULT: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
