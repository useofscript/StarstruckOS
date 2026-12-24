# Kernel hooks for Fyxa WRAITH

Status: the wire format and the no-answer rules exist (Dec 23, 2026,
`rust/kernel/src/wraith_hooks.rs`, `kernel/x86_64/wraith_hooks.h`), and so
does the timed sleep the 2-second wait uses, the WRAITH registration, the
program-start check in `spawn` and process control (pause, resume, end). The other hooks come next, one small PR each
(see "Build order").

WRAITH, the built-in malware protection, runs as a user-space service
(`docs/security/WRAITH.md`). It needs the kernel to tell it when a program
starts, when files change and when a program tries something risky, and to
let it pause or end a program (`docs/security/WRAITH_PROTECTIONS.md` §5.1,
`WRAITH.md` §10). This page is the kernel's side of that contract. The rules
WRAITH applies stay in `rust/wraith`; nothing here changes them.

## Principles

- **The PC never freezes because of WRAITH.** The kernel waits at most
  2 seconds for any answer, never longer, and a missing, late or malformed
  answer is handled by a fixed rule (below).
- **Light.** One fixed-size record per event, no allocation per event, no
  timers of its own: waits use the existing 100 Hz tick, checked by the
  bootstrap loop that already runs every slice.
- **One service.** Only one WRAITH service can be registered at a time, and
  only through a handle the kernel hands to the program it starts as WRAITH.
  No other program can register, read events or answer.

## Records

Every event is one 64-byte record, the size of one channel message
(`ipc-channels.md`), little-endian:

| Bytes | Field |
|---|---|
| 0-1 | layout version (1) |
| 2-3 | kind: 1 launch, 2 guarded action (questions); 3 file change, 4 hiding, 5 dropped (notices) |
| 4-7 | sequence: names the question in the answer; 0 for notices |
| 8-11 | process id the event is about |
| 12-15 | reserved, 0 |
| 16-23 | kernel monotonic time in milliseconds |
| 24-63 | kind's fields, unused bytes 0 |

| Kind | Fields (from byte 24) |
|---|---|
| Launch | origin (0 unknown, 1 base system, 2 signed package, 3 local build, 4 from outside), parent process id, Storage file id, Storage change counter, image size |
| Guarded | action (1 protected area write, 2 startup entry, 3 recovery point delete, 4 other process's memory, 5 debugger attach), target class, target process id |
| File change | change (1 overwrite, 2 rename, 3 delete, 4 create), flags (owner's file, extension changed, scrambled-looking) |
| Hiding | sign (1 deleted own program file, 2 took a system program's name, 3 hidden from the process list) |
| Dropped | how many notices were dropped since the last one delivered |

The lists match `rust/wraith`'s types (`launch::Origin`,
`behavior::GuardedAction`, `behavior::FileChange`, `behavior::HidingSign`),
so the service maps them one to one.

An answer is a 16-byte record: version, kind `0x100`, the question's
sequence, and 1 (allow) or 2 (block); every other byte 0. A malformed answer
is treated as no answer.

## When no answer comes

| Question | No answer (service not running, over 2 s, malformed) |
|---|---|
| Program start, before any WRAITH service has registered since boot | **Runs.** This build has no WRAITH service yet, or it has not started; WRAITH's checks cannot be applied without WRAITH. |
| Program start, after a service has registered ("armed") | WRAITH's own rule (`wraith::launch::decide_without_service`, WRAITH.md §3.2): **base system and signed packages run; anything else is not started.** An origin Storage could not give counts as "anything else". |
| Guarded action | **Allowed** (WRAITH_PROTECTIONS.md §5.1: behavior monitoring must never stop the system from working). |
| File change, hiding (notices) | Nothing waits; a notice that does not fit is dropped and counted. |

The program-start rule is WRAITH's, not the kernel's choice: once WRAITH is
part of the system, a program from outside the system does not start while
WRAITH cannot check it ("Fyxa WRAITH isn't running, so this app was not
started."). Nothing freezes either way: the answer is final after 2 s.

## Build order

What the kernel can own now, and what waits on other areas:

| Step | What | Waits on |
|---|---|---|
| 1 | Wire format and no-answer rules (this page). **Done.** | |
| 2 | Timed sleep: a task sleeps until woken or until a tick deadline; the bootstrap loop wakes expired sleepers (`starstruck_x64_scheduler_block_current_until`, `_wake_expired`). **Done.** | |
| 3 | WRAITH registration: `starstruck_x64_wraith_register` makes WRAITH's channel, keeps one end and gives the other to the program the kernel starts as WRAITH (no system call can register); "armed" from then until the next boot. **Done.** | Security for the WRAITH service program itself, which the kernel then starts at boot |
| 4 | Launch hook in `spawn`: before loading, send a launch question and sleep up to 2 s for the answer (one question at a time); apply the no-answer rule. A refused start returns `-EACCES` (-13). **Done.** Origin is "unknown" for now: `spawn` starts an image from the caller's memory, which has no file. The kernel's own built-in programs are not asked. | Storage's file facts (#381: outside mark, file id, change counter) for starts from a file, once there is a start-from-file call |
| 5 | Process control: `process_control` (system call 11) pauses, resumes or ends a program by process id, only with a handle to the service's end of WRAITH's channel and only for programs started with `spawn` (never WRAITH itself). Ending uses `process_kill`'s path (#378); a paused program is never picked to run until resumed. **Done.** | Process ids of programs in events beyond the asker's (the launch record's `pid` stays 0 until a start-from-file call can name the new program) |
| 6 | Guarded-action question: the kernel's half (ask, sleep up to 2 s, allow on no answer). Memory access to another process and debugger attach are the kernel's own and get hooked as those calls are added (neither exists yet). | Storage for protected-area writes, startup entries and recovery point deletes, which happen in Storage's paths |
| 7 | Notice queue: a small fixed ring for file-change and hiding notices, dropped and counted when full. | Storage to send file changes from its write, rename and delete paths, with the owner's-file and scrambled-content facts |
| 8 | Process facts (origin, system updater, `spm`, recovery tool, started from a trusted launcher). | Storage (origin), Packages (`spm`), Security (which programs are the updater and recovery tools, trusted launcher) |
| 9 | WRAITH's system identity with read-only access to every file, granted as handles. | Security (credentials and the privileged broker), Storage (file handles) |

## How the program-start check works

1. `spawn` (system call 8) checks its arguments, then asks WRAITH before
   anything is loaded: a launch record goes out on the kernel's end of the
   channel and the service's receiver is woken.
2. The calling program sleeps until the answer, the service's end closing, or
   the deadline (200 ticks, 2 s), whichever is first. Answers to earlier,
   timed-out questions are dropped by their sequence number.
3. Allow: the program is loaded as before. Block, or no answer and the
   no-answer rule says block: `spawn` returns `-EACCES` and nothing is
   loaded.
4. If another question is already waiting, the caller waits a tick at a time
   for it (never past its own 2 s). A killed asker's question stops counting
   at its own deadline.

The boot self-test (`run_wraith_launch_smoke`, marker "WRAITH launch check
smoke passed") registers a stand-in service, has it allow, block, stay
silent (2-tick deadline in the test) and quit, checks the four results, then
forgets the stand-in so the running system is not armed by it.

## Process control

`process_control(handle, pid, action)`, system call 11, with action 1
(pause), 2 (resume) or 3 (end):

- The handle must be the service's end of the kernel's WRAITH channel, with
  the receive right; any other handle gives `-EACCES`, and so does a handle
  to a stand-in the kernel has since forgotten.
- `pid` names a program started with `spawn` and not yet cleaned up
  (`-ESRCH` otherwise); WRAITH cannot name itself (`-EINVAL`).
- Pause: the scheduler never picks the program, even when it is ready;
  wakes still reach it, so it carries on where it was once resumed. Pausing
  twice is harmless. A paused program can still be ended.
- End: the program ends with the killed status, as with `process_kill`, and
  is cleaned up as usual; its parent's `process_wait` sees the status.

## Memory

The format code is about 2 KiB of kernel text. The later steps are budgeted
in their own PRs against the kernel RAM limit
(`performance-budget.md`, 7,552 KiB).
