# Per-program limits

Status: limits on channels and child programs exist (Dec 24, 2026,
`rust/kernel/src/program_limits.rs`, `kernel/x86_64/program_limits.h`). A
memory limit comes with the first call that lets a program ask for memory.

The kernel keeps its shared pools small on purpose, to save RAM: the whole
system has 8 message channels (`ipc-channels.md`) and 4 child-program records
(`program-spawn.md`). Without limits, one program stuck in a loop could take
all of them, and every other program's `channel_create` or `spawn` would
fail. Each limit leaves at least half of its pool for everyone else.

| Resource | Pool (whole system) | Limit per program | When it is checked | Over the limit |
|---|---|---|---|---|
| Message channels | 8 channels (16 ends) | 8 channel ends held, so at most 4 whole channels | `channel_create` (system call 5) counts the channel handles in the caller's table | `-EMFILE` (-24); nothing is created |
| Child programs | 4 child records | 2 children started and not yet cleaned up | `spawn` (system call 8), before WRAITH is asked and before anything is loaded | `-EAGAIN` (-11); try again once a child has ended |
| Handles | 32 per program (`handles.md`) | the table itself | every call that adds a handle | `-EMFILE` |
| Memory | free RAM | bounded by `spawn` today (see below) | | |

## Notes

- **Channel ends from elsewhere count.** Ends a program received through
  `spawn` count toward its 8 when it creates a channel of its own. A
  program can still receive ends past the limit: the limit only stops it
  making new channels.
- **A child counts until the kernel cleans it up.** That happens within a
  pass of the bootstrap loop after it ends, so the slot frees almost at
  once. Children the kernel starts itself (id 0) count for nobody.
- **A child of a child counts for its own parent**, not for the first
  program, so a chain of programs is still bounded by the 4 records.
- **Memory:** programs have no call to ask for memory yet. A program
  started with `spawn` gets at most a 64 KiB image, its stack, up to 16
  page-table pages and a 2-page kernel record, and with 2 children each, a
  program's tree is bounded too. A page quota per program comes with the
  first memory call.
- **Error choice:** `-EMFILE` and `-EAGAIN` follow the common meaning: "too
  many for this program" and "not now, wait for one to end". `-ENFILE`
  (-23) still means the system-wide pool is full.

## Memory and speed

No new kernel data: the child count reads the spawner's 4 records and the
channel count reads the caller's 32 handle slots, only in those two calls.
