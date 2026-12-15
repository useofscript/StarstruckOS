# Handles

A handle is the number a program uses to name a kernel object it was given:
later an IPC channel, a shared memory region or an open file. Programs never
see kernel pointers or object ids, only handles in their own table. This is
the first piece of the P3 goal "handle ownership" in `docs/ROADMAP.md`.

Status (Dec 15, 2026): the table exists in `no_std` Rust
(`rust/kernel/src/handle_table.rs`) with a C header
(`kernel/x86_64/handle_table.h`), Rust unit tests and a C ABI test
(`make test-x64-handle-table`). It is not yet attached to user processes or
reachable from syscalls; the next steps below do that.

## Design

- **Fixed size.** 32 slots of 8 bytes, 264 bytes per process, no allocation.
  32 is enough for a small service (a few channels and memory regions) and
  keeps the per-process cost low. The limit is also a resource limit: a
  program cannot pin unbounded kernel objects through handles.
- **Handle value.** `generation << 16 | (slot + 1)`. Value 0 is never valid.
  Each slot remembers its generation; filling it again bumps the generation,
  so a stale handle value can never reach a newer object in the same slot.
  The generation skips 0 when it wraps.
- **Kind and rights.** Every entry has a non-zero kind (what sort of object)
  and a non-zero rights byte (what the holder may do). A lookup names the kind
  it expects and the rights it needs, so passing a memory handle where a
  channel is expected fails instead of being misread.
- **Rights only shrink.** Duplicating a handle keeps or drops rights; asking
  for a right the source does not have fails with `EACCES`.
- **Teardown.** `take_next` closes the lowest open handle and returns its kind
  and object, so process exit can drop each kernel reference in a loop without
  callbacks across the FFI boundary.
- **No internal locking.** The owning process's lock (or the single-CPU
  scheduler today) serializes access, like the address-space mapping records.

Errors use the syscall ABI's negative errno values: `EBADF` (not an open
handle: closed, stale or malformed), `EINVAL` (bad argument or wrong kind),
`EACCES` (missing right), `EMFILE` (table full).

## Memory and speed

- 264 bytes per process once attached. The kernel image carries about
  2 KiB of table code from now on (the kernel link keeps exported Rust
  functions).
- Lookup and close are O(1): the slot comes straight from the handle value.
  Insert scans at most 32 small entries.

## Owned by a process

A user process can own one handle table
(`starstruck_x64_user_process_attach_handles` in `kernel/x86_64/user_process.h`).

- The process keeps a pointer to the table, not the table itself. The
  scheduler stores a copy of each running process's descriptor in every task
  slot, so embedding 264 bytes would cost that much again per slot. The
  pointer costs 8 bytes per process and per task slot (256 bytes of kernel
  RAM for the 32 slots).
- Attach only before the process is scheduled, only an empty and valid table,
  and only once. The table cannot be swapped later.
- Teardown calls `starstruck_x64_user_process_close_handles` with a release
  callback, after the process has left the scheduler. It closes every open handle and calls the callback once per handle
  with its kind and object, so the owner can drop the object's reference.
- `starstruck_x64_user_process_destroy` refuses while the table still has open
  handles, or fails validation, so a reference can never leak when a process
  goes away.
- The hot syscall check (`starstruck_x64_user_process_validate`) does not walk
  the table, so system calls pay nothing for this.

## Reaping a process

`starstruck_x64_user_process_reap` (`kernel/x86_64/user_process_reap.h`)
finishes a process whose task has ended, in ownership order: read the exit
status (if it exited through the exit call), reap the scheduler task, close
every handle through the release callback, then destroy the descriptor.
Everything it can check (binding, table validity, a callback when handles are
open, the task really being finished) is checked before anything is released,
so a refusal leaves the process untouched. The ring-3 boot smoke now attaches
a table with one handle and finishes through this call, so every boot checks
that a real exit closes the handles.

While adding it, `starstruck_x64_scheduler_reap` was fixed to refuse a task
that is ready but has never run. Its stack is inactive too, and the old code
released the task's address-space reference before the runtime refused to
reap it, leaving a scheduled task without that reference.

Programs launched from an ELF file get their table at launch:
`starstruck_x64_user_process_launch_elf` takes an optional table, sets it up
empty and attaches it before the process is scheduled. If that fails, the
process is destroyed and the image unloaded, so nothing half-made is left.

## Next steps

1. Add `close` and `duplicate` syscalls that go through the table.
2. Use handles for the first IPC object (a bounded message channel).
