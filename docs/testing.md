# Testing

## Environment of the recorded results

- QNX SDP 8.0, target x86_64, images built with `mkqnximage --type=qemu`
- QEMU 8.2.2 with KVM, in WSL2 Ubuntu 24.04, on a Windows 11 host
- Two images: no policy, and `--secpol=secure --policy=policy/qemu-x86_64.secpol`

Raspberry Pi 5 runs: **NOT RUN** (no hardware available at the time of
writing). The `aarch64le` build compiles with the same warning set.

## Suites

**Unit** (`tests/unit/test_core.c`, 13 tests, run on QNX): clean cycles,
inclusive limits, late reports, silent-task detection charged once, sequence
errors, alive misses, simultaneous alive and deadline expiry, the full ladder
and watchdog latch, strike recovery, strikes kept across restarts, stopped
tasks, invalid input, event-ring overflow.

**System** (`tests/system/scenario.sh`, runs on the target):

| Stage | What is checked |
|---|---|
| Start | daemon ready, demo registered, status file served |
| S | 10 forged pulses from a non-owning connection are rejected; task unaffected |
| R | unauthorised registration: denied with EPERM under the policy (allowed for root without one) |
| C | 300 ms stall caught by the tick (deadline) and by alive supervision; black box verdict BLOCKED in NANOSLEEP |
| B | skipped step caught as a sequence error |
| H | priority-30 CPU hog: deadline detected; verdict INTERFERENCE naming `lw_rogue`; supervisor still running |
| A | 8-cycle overrun: deadline detected; degrade at strike 3 and acknowledged by the task; restart at strike 6; respawn and re-registration with strikes kept; verdict SELF OVERRUN |
| D | repeated failures after restarts reach strike 12: watchdog withheld, reported in the status file |
| Shutdown | SIGTERM stops the daemon and its tasks; no orphan; black box stops cleanly |

## Results

| Run | Result |
|---|---|
| Unit, QNX x86_64 | 13/13 |
| System, no policy | 31/31 |
| System, secure policy, 3 consecutive runs | 33/33 each |
| System, secure policy, via `scripts/qemu.sh test` | 33/33 |

## Defects found by testing, and what was done

1. A unit test expected one violation where the core correctly raised two
   (alive and deadline expiring on the same tick). Test fixed; a dedicated test added.
2. `recover_after = 600` overflowed an 8-bit field (to 88); caught by
   `-Werror`, field widened to 16 bits.
3. After the privilege transition, type names were unavailable; fixed by
   opening the policy once with `secpol_open(NULL, SECPOL_USE_AS_DEFAULT)`.
4. Stopping the daemon could orphan the demo; latewatchd now stops launched
   tasks on SIGTERM/SIGINT, with a test.
5. VM scheduling jitter (uninjected delays of several milliseconds on 0.2 to
   1 ms steps) caused intermittent extra strikes. The supervisor was right to
   report them; the demo's limits were widened and its ladder raised so the
   tests depend only on injected faults.
6. The black box could not name a process that had exited before analysis;
   names now come from `PROCCREATE_NAME` events in the trace.
7. Under the secure policy the recorder failed to start (`public_channel` was
   missing from its hand-written rules); added.
8. Test-harness issues (log overwritten by a non-append writer, a `pidin`
   format not supported on QNX, PowerShell dropping empty arguments) fixed.
