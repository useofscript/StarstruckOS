# Service manager and per-service budgets

Status: plan (Dec 24, 2026). Steps 1 to 3, processor-time accounting,
processor-time budgets and limits carried per program, are done. ROADMAP P3: "Add a deterministic service manager and per-service
memory/CPU budgets."

A service is one of the system's own background programs: today WRAITH,
the audio core and, later, the network stack, the update agent and, on the
Server edition, the Guts & Bolts servers (`server-edition.md`). A service
manager starts them in a fixed order, restarts one that crashes, and gives
each a budget of memory and processor time that the kernel enforces, so one
service can never slow down or starve the desktop or another service.

## Principles

- **Deterministic.** The same services start in the same order on every
  boot, from declarations on disk, not from scripts. Nothing starts because
  a program asked for it unless its declaration allows that.
- **The kernel enforces, the manager decides.** The kernel only counts and
  stops: memory pages, children, channels (`program-limits.md`) and
  processor time. Which service gets what is the manager's business,
  written in each service's declaration.
- **No escalation.** A program can give a child at most what it has left
  itself. The service manager gets its budgets from the kernel at boot; a
  service cannot hand out more than it was given.
- **Light.** One manager program, a fixed table of services, no daemons of
  its own. The kernel side is a few counters per program.

## Budgets

| Budget | Counted as | Enforced how | Default for a program today |
|---|---|---|---|
| Processor time | 100 Hz timer ticks that find the program running in user mode | A program at its share within a 1-second window waits until the next window (a scheduler hold like #401's pause, kept apart from it so WRAITH's pause and the budget never undo each other) | no share by default; a parent can give a child a share, and a budgeted parent's children always have one no bigger than its own |
| Extra memory | pages from `memory_grow` | refused past the limit (`-ENOMEM`) | 64 pages (`program-limits.md`) |
| Children | live children started with `spawn` | refused past the limit (`-EAGAIN`) | 2 |
| Channels | channel ends held | refused past the limit (`-EMFILE`) | 8 ends |

The defaults stay for ordinary apps. A service's declaration can ask for
different numbers, within what its parent has left.

## Build order

| Step | What | Waits on |
|---|---|---|
| 1 | Processor time per program: the timer counts each tick that finds a program running (`starstruck_x64_scheduler_cpu_ticks`). **Done.** | |
| 2 | Processor-time budget: a share per program (in ticks per 100-tick window, `starstruck_x64_scheduler_set_cpu_share`); at its share the timer pauses it until the next window starts (`starstruck_x64_scheduler_roll_cpu_window`, called by the bootstrap loop). Kernel-set only until step 3; no program has a share by default. **Done.** | Desktop: showing processor time in the Task Manager |
| 3 | Budgets per program instead of one fixed set: each spawn record carries the child's limits (pages, children, channel ends, processor share; `struct starstruck_program_limits`). `spawn` takes optional limits in R8, never more than the parent's own (`-EPERM`); without them the child gets the defaults lowered to the parent's, and the parent's share. **Done.** | |
| 4 | The service manager program: a small Rust program the kernel starts first. It reads the service declarations, starts each service with `spawn`, its handles and its budgets, in order; waits on them with `process_wait`; restarts a crashed one with back-off (1 s, 2 s, 4 s, then gives up and logs), waiting with `sleep` (system call 13, done Dec 24, 2026). | Storage: starting a program from a file; Packages/Security: signed service declarations (`package-management.md`) |
| 5 | Service identities: each service runs under its own credential, never an administrator's. | Security: credentials (`privilege-management.md`) |
| 6 | Move in-kernel services out into services: WRAITH (today `wraith_service_start` in the kernel), the audio core. | Their owners (Security, Drivers/audio) |

## Memory and speed

Step 1 adds 8 bytes per task slot (32 slots, 256 bytes) and one increment
per timer tick while a program runs. Step 2 adds 12 bytes per task slot
(384 bytes), a comparison per timer tick and, once a second, one pass over
the 32 slots in the bootstrap loop. Each later step lists its own cost.

Step 3 adds 16 bytes per child record (4 records) and, per `spawn`,
`channel_create` or `memory_grow`, one look through the 4 child records.

The spawn boot self-test now asks for a child with 3 children (refused with
`-EPERM`), then starts its ping/pong child with 4 pages: the child's
`memory_grow(5)` gets `-ENOMEM` where a default child gets its pages.

The boot self-test "processor-time budget smoke" gives a program that never
yields a share of 1 tick in a 3-tick test window: it must wait for the next
window and still finish.
