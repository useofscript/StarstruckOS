# Initial x86-64 user syscall ABI

## Register contract

The initial ABI uses a DPL3 interrupt gate at vector `0x80`.
Arguments follow the Linux-style x86-64 register convention:

| Register | Meaning |
|---|---|
| RAX | Syscall number |
| RDI | Argument 1 |
| RSI | Argument 2 |
| RDX | Argument 3 |
| R10 | Argument 4 |
| R8 | Argument 5 |
| R9 | Argument 6 |
| RAX on return | Result; negative values are negated errno values |

Initial calls:

| Number | Name | Arguments | Result |
|---:|---|---|---|
| 0 | `exit` | status in RDI | Does not return |
| 1 | `write` | fd in RDI, user buffer in RSI, byte count in RDX | Bytes written or negative errno |
| 2 | `yield` | none | 0 on resume |
| 3 | `close` | handle in RDI | 0 or negative errno |
| 4 | `duplicate` | handle in RDI, rights in RSI | New handle or negative errno |
| 5 | `channel_create` | address of two u32s in RDI | 0 (both handles stored), `-EMFILE` (the caller already holds 8 channel ends, see `program-limits.md`), or negative errno |
| 6 | `channel_send` | handle in RDI, user buffer in RSI, length (0..64) in RDX | 0 or negative errno |
| 7 | `channel_receive` | handle in RDI, user buffer in RSI, capacity in RDX, flags in R10 (0, or 1 = do not wait) | Message length (with flags 0 the caller sleeps until a message arrives or the other end closes), `-EAGAIN` (empty, with flag 1), `-EINVAL` (unknown flag), or negative errno |
| 8 | `spawn` | ELF image in RDI, image size (1..64 KiB) in RSI, u32 handle list in RDX, handle count (0..8) in R10, optional limits for the child in R8 (address of 4 u32: extra pages, children, channel ends, processor share; 0 = the defaults, lowered to the caller's own) | Process handle for the child, `-EAGAIN` (the caller has as many children running as its limit allows, see `program-limits.md`), `-EPERM` (limits above the caller's own), `-EINVAL` (limits above what the kernel supports), `-EACCES` (Fyxa WRAITH refused the start, see `wraith-hooks.md`), or negative errno |
| 9 | `process_wait` | process handle in RDI, address of a u64 in RSI | 0 (exit status stored; the caller sleeps until the child has ended), `-EAGAIN` only if the kernel could not put the caller to sleep, or negative errno |
| 10 | `process_kill` | process handle (with the `KILL` right) in RDI | 0 (the child has ended, or had already), `-EACCES` (no kill right), `-EINVAL` (not a process handle, or the caller itself), or negative errno |
| 11 | `process_control` | Fyxa WRAITH only: the service's end of the kernel's WRAITH channel in RDI, process id in RSI, action in RDX (1 pause, 2 resume, 3 end) | 0, `-EACCES` (not WRAITH's channel), `-ESRCH` (not a live program started with `spawn`), `-EINVAL` (bad id or action, or WRAITH itself), or negative errno (see `wraith-hooks.md`) |
| 12 | `memory_grow` | page count in RDI (1..64) | Address of the first new page (zeroed, read/write, not executable), `-EINVAL` (0 pages), `-ENOMEM` (past the program's 64-page limit, or out of memory; nothing added; see `program-limits.md`) |
| 13 | `sleep` | milliseconds in RDI (0..60000) | 0 once at least that long has passed (rounded up to whole 10 ms timer ticks; the caller uses no processor time meanwhile, and 0 ms returns at once), `-EINVAL` (over a minute) |

`close` and `duplicate` work on the caller's handle table; see
`handles.md` for their errors and how each handle holds one object
reference. The channel calls are described in `ipc-channels.md`, and
`spawn` in `program-spawn.md`.

The initial `exit` implementation records the supplied status in the scheduler task
until the bootstrap context reaps it; parent wait/notification semantics are not
yet implemented. The initial `write` implementation accepts descriptors 1 and 2, limits each
request to 4096 bytes, copies through the address-space's bounded pinned-page
copy helper, and passes kernel-owned chunks to a supplied output callback.
It never dereferences a user virtual address directly.

## Dispatch validation

Validation is split by what each check needs:

- **Rust (`rust/kernel/src/syscall_args.rs`, `no_std`):** the syscall table
  (`starstruck_rust_syscall_decode`) and the numeric checks on `write`
  arguments (`starstruck_rust_syscall_write_check`). These are pure functions:
  they never read user memory, page tables or scheduler state. The write check
  runs in a fixed order so error results stay stable: bad descriptor
  (`-EBADF`), then oversized length (`-EINVAL`), then a zero length (returns 0
  without reading the buffer), then a missing output sink (`-EIO`), then a
  buffer outside `[USER_BASE, USER_LIMIT)` (`-EFAULT`, end checked by
  subtraction). A range it accepts is only numerically valid.
- **C (`kernel/x86_64/syscall.c`):** everything that needs live kernel state,
  listed below, plus the bounded copy from user memory and the output call.
  The C side re-checks that an accepted length still fits its 4096-byte
  bounce buffer before copying, so a fault on the Rust side cannot overflow it.

`kernel/x86_64/syscall_args.h` declares the Rust functions. The C test
`kernel/tests/syscall_args_test.c` (`make test-x64-syscall-args`) checks the
Rust constants against the C headers at every boundary, and the existing
dispatcher test now runs against the Rust checks.

The dispatcher accepts only a normalized vector-`0x80` frame with no error
code and a valid CPL3 return frame. It verifies the current scheduler task,
bound process descriptor snapshot, private CR3, executable user RIP, and
writable user stack before dispatching. User pointers are copied only through
the address-space API.

Unknown calls return `-ENOSYS`; invalid descriptors return `-EBADF`;
invalid ranges return `-EFAULT`; oversized writes return `-EINVAL`.

## Current integration boundary

The vector-`0x80` DPL3 gate, assembly entry stub, C dispatcher, and IRETQ
transition are connected in a controlled UEFI boot smoke test. The test runs
a small user program that writes a message, yields to the bootstrap context,
resumes, exits with a status code, and is then reaped. The UEFI test checks the
user-written output and the kernel's post-cleanup success marker.

This is not yet a general user-program loader or application environment.
There is no parent wait API, filesystem-backed executable loader, process
creation service, timer preemption, or SMP scheduling. `SYSRETQ` remains
unused; syscall returns use the validated `IRETQ` frame.
