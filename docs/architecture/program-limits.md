# Per-program limits

Status: limits on channels, child programs and extra memory exist (Dec 24,
2026, `rust/kernel/src/program_limits.rs`, `kernel/x86_64/program_limits.h`).

The kernel keeps its shared pools small on purpose, to save RAM: the whole
system has 8 message channels (`ipc-channels.md`) and 4 child-program records
(`program-spawn.md`). Without limits, one program stuck in a loop could take
all of them, and every other program's `channel_create` or `spawn` would
fail. Each limit leaves at least half of its pool for everyone else.

The numbers below are the defaults. Since service-manager step 3 each
program carries its own limits in its spawn record: a parent can pass
smaller ones to `spawn` (R8), never larger ones than its own (`-EPERM`).
Without R8 the child gets the defaults, lowered to the parent's own limits,
and the parent's processor-time share. A program the kernel starts itself
has the defaults.

| Resource | Pool (whole system) | Default limit per program | When it is checked | Over the limit |
|---|---|---|---|---|
| Message channels | 8 channels (16 ends) | 8 channel ends held, so at most 4 whole channels | `channel_create` (system call 5) counts the channel handles in the caller's table | `-EMFILE` (-24); nothing is created |
| Child programs | 4 child records | 2 children started and not yet cleaned up (a parent can give a child 0, so it can start none) | `spawn` (system call 8), before WRAITH is asked and before anything is loaded | `-EAGAIN` (-11); try again once a child has ended |
| Handles | 32 per program (`handles.md`) | the table itself | every call that adds a handle | `-EMFILE` |
| Extra memory | free RAM | 64 pages (256 KiB) asked for with `memory_grow` | `memory_grow` (system call 12) counts the pages in the caller's heap window | `-ENOMEM` (-12); nothing is added |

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
- **Memory:** a program started with `spawn` gets at most a 64 KiB image,
  its stack, up to 16 page-table pages and a 2-page kernel record. On top
  of that it may ask for 64 pages with `memory_grow` (below). With 2
  children each, a program's tree is bounded too.

## memory_grow

`memory_grow(page_count)`, system call 12, adds `page_count` zeroed,
writable, not-executable pages to the caller's memory and returns the
first new page's address:

- Pages go in a heap window of 256 pages (1 MiB) that starts 256 MiB into
  the user range (`STARSTRUCK_ADDRESS_SPACE_HEAP_BASE`), away from program
  images and stacks. Each call continues right after the last one, so a
  program's extra memory is one block.
- All or nothing: if memory runs out halfway, the pages that call added go
  back and the call returns `-ENOMEM`.
- Pages stay until the program ends; there is no call to give some back
  yet. That keeps a running program's page tables to additions only, so no
  page it uses can disappear under it.
- A running program's memory layout is otherwise frozen while it runs
  (`address_space.h`); growing the heap is the one change allowed, because
  it only adds pages in an empty part of the window.
- **Error choice:** `-EMFILE` and `-EAGAIN` follow the common meaning: "too
  many for this program" and "not now, wait for one to end". `-ENFILE`
  (-23) still means the system-wide pool is full.

## Memory and speed

No new kernel data: the child count reads the spawner's 4 records, the
channel count reads the caller's 32 handle slots and the memory count reads
its mapping list (at most 256 entries), only in those calls. Extra memory
comes from free RAM, not from the kernel's own budget.
