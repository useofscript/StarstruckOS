# Recovery loop guard (SSRG)

Fyxa Sentinel recovery must never trap a computer in a restart loop
([fyxa-sentinel.md](../architecture/fyxa-sentinel.md) section 3: "A recovery
loop guard is mandatory"). This guard covers two kinds of loop:

1. **Recovery itself keeps crashing.** The loader tries the main recovery
   image twice, then the known-good fallback recovery image twice. After that
   it stops on a plain screen that says recovery could not start and asks for
   a StarstruckOS recovery USB stick. It never restarts by itself from there.
2. **A repair doesn't stick.** Sentinel fixes something, the system restarts,
   fails again, and recovery starts again. After three such trips with no
   healthy start in between, Sentinel stops running Automatic fixes on its
   own. It explains what it found and asks the owner before every step.

Code: `boot/state/recovery_guard.{h,c}` (C, no allocation, no C library, for
the UEFI loader and the kernel). Tests: `make test-recovery-guard` (in
`make test`).

## The record

A 32-byte record, stored twice (A/B) in Storage's protected area like the
other boot records. The newer valid copy wins (wrap-safe sequence numbers;
equal numbers prefer A). Little-endian; bytes 19 to 27 must be zero.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `SSRG` |
| 4 | 2 | version, 1 |
| 6 | 2 | size, 32 |
| 8 | 8 | sequence number |
| 16 | 1 | failed starts: recovery starts in a row that never reached "recovery is up" |
| 17 | 1 | cycles: trips into recovery after a failed boot since the last healthy normal start |
| 18 | 1 | last image: 0 main, 1 fallback |
| 19 | 9 | reserved, 0 |
| 28 | 4 | CRC-32 of bytes 0 to 27 |

Both counters stop at 255 instead of wrapping back to 0.

## Who writes what

| Moment | Who | Call | Effect |
|---|---|---|---|
| Recovery is needed | Loader | `starstruck_recovery_guard_decide` | Picks main, fallback or stop. Counts the start **before** it happens, so a crash leaves the count raised. |
| Sentinel's screen shows and its journal reads | Sentinel | `starstruck_recovery_guard_recovery_up` | Failed starts back to 0. Cycles stay. |
| The normal system reaches its health checkpoint | Kernel | `starstruck_recovery_guard_system_healthy` | Both counters back to 0. |
| Owner picks "Try recovery again" after a stop | Loader boot menu | `starstruck_recovery_guard_owner_retry` | Failed starts back to 0. Cycles stay, so Sentinel still asks before each fix. |

A trip that the owner starts from the boot menu does not count as a cycle,
because nothing failed. It still counts as a start, so a crashing recovery
image is caught either way.

## Safety rules for the loader

- Write the record returned by `decide` (and flush it) **before** starting
  recovery. If that write fails, start nothing by itself: show the boot menu.
- If neither copy is valid (`ERR_NO_COPY`), don't start recovery by itself
  either: show the boot menu and let the owner choose. A guard that can't
  count can't stop a loop.
- The fallback image counts only if it is verified (signature and hashes)
  before it is offered.
- The stop screen waits for the owner. It may offer "Try recovery again",
  "Start normally" and "Turn off", and nothing restarts on a timer.

## What this needs from Storage

Two 32-byte copies in the protected state area, readable and writable by
the loader, the kernel and Sentinel. Listed in
[STORAGE_NEEDS.md](STORAGE_NEEDS.md).

## Choices made (and why)

- **2 + 2 tries.** One retry covers a one-off glitch, such as a power cut
  during start. A third try of the same image rarely helps and costs the
  owner time.
- **Count before starting.** The same trick as the A/B trial boots: a crash
  can't skip the count.
- **Three cycles before asking.** Enough for Sentinel to try a couple of
  different fixes. After that, more automatic fixes are more likely to make
  things worse than better.
- **A separate record** rather than spare bits in the boot-state record.
  Recovery, the loader and the kernel each change different fields, and a
  small record of its own keeps each write simple.

## Still to do

- Wiring into the loader, Sentinel and the kernel's health checkpoint. It
  needs Storage's protected area and the recovery runtime.
- The stop screen and boot menu choices (Desktop and the loader's menu).
