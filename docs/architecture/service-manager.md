# Service manager and per-service budgets

Status: plan (Dec 24, 2026). Step 1, processor-time accounting per program,
is done. ROADMAP P3: "Add a deterministic service manager and per-service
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
| Processor time | 100 Hz timer ticks that find the program running in user mode | A program over its share within a 1-second window is paused (the scheduler's pause from #401) until the next window | no limit yet (step 2) |
| Extra memory | pages from `memory_grow` | refused past the limit (`-ENOMEM`) | 64 pages (`program-limits.md`) |
| Children | live children started with `spawn` | refused past the limit (`-EAGAIN`) | 2 |
| Channels | channel ends held | refused past the limit (`-EMFILE`) | 8 ends |

The defaults stay for ordinary apps. A service's declaration can ask for
different numbers, within what its parent has left.

## Build order

| Step | What | Waits on |
|---|---|---|
| 1 | Processor time per program: the timer counts each tick that finds a program running (`starstruck_x64_scheduler_cpu_ticks`). **Done.** | |
| 2 | Processor-time budget: a share per program (in ticks per 100-tick window); over it, the program is paused until the next window starts; the bootstrap loop resumes it. Shown to the Task Manager. | |
| 3 | Budgets per program instead of one fixed set: each spawn record carries the child's limits (pages, children, channels, processor share), never more than the parent has left; `spawn` gets an optional limits argument. | |
| 4 | The service manager program: a small Rust program the kernel starts first. It reads the service declarations, starts each service with `spawn`, its handles and its budgets, in order; waits on them with `process_wait`; restarts a crashed one with back-off (1 s, 2 s, 4 s, then gives up and logs). | Storage: starting a program from a file; Packages/Security: signed service declarations (`package-management.md`) |
| 5 | Service identities: each service runs under its own credential, never an administrator's. | Security: credentials (`privilege-management.md`) |
| 6 | Move in-kernel services out into services: WRAITH (today `wraith_service_start` in the kernel), the audio core. | Their owners (Security, Drivers/audio) |

## Memory and speed

Step 1 adds 8 bytes per task slot (32 slots, 256 bytes) and one increment
per timer tick while a program runs. Each later step lists its own cost.
