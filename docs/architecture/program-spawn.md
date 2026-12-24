# Starting programs with handles ("spawn")

Status: the kernel can start a program from a static ELF image and move
handles into it (`kernel/x86_64/program_spawn.{h,c}`, Dec 21, 2026), and
programs can do the same with the `spawn` system call (number 8). Boot
smokes: "spawn with handles" (the kernel starts a program) and "spawn
system call" (a ring-3 program starts another one and talks to it).

## What it does

`starstruck_x64_spawn(spawner, image, size, parent_table, handles, count,
&task_id)`:

1. Checks every handle to pass: each must exist in the parent's table and
   appear once. At most 8 handles per spawn.
2. Takes a free child record (at most 4 children at a time).
3. Creates the child's address space and starts the program with the normal
   ELF loader (`starstruck_x64_user_process_launch_elf`). Before the program
   can run, the loader puts the passed objects into its fresh handle table,
   in the order given, so the child finds them at `0x10001`, `0x10002`, ...
4. Closes the passed handles in the parent. The object references move with
   the handles, so nothing is retained or released on the way.

If any step fails, nothing changes for the parent: it keeps its handles, and
the child's memory is given back. Errors are negative errno values: `-EINVAL`,
`-EBADF` (missing or repeated handle), `-EAGAIN` (no free child record),
`-ENOMEM`, `-ENOEXEC` (not a valid program) and `-EIO` (cleanup after a
failure did not finish; that memory is then never reused).

`starstruck_x64_spawn_reap_exited` finishes one child that has exited: it
reaps the task, closes the child's handles (dropping their references through
the release callback), destroys its address space and frees its record. It
returns the child's task id and exit status.

## The `spawn` system call

`spawn(image, image_size, handles, handle_count)`: RDI is the address of a
static ELF image in the caller's memory, RSI its size (1 byte to 64 KiB),
RDX the address of a u32 array of the caller's handles and R10 how many
(0 to 8). R8 is optional: the address of the child's limits (4 u32: extra
pages, children, channel ends, processor share), never more than the
caller's own (`-EPERM`); 0 gives the defaults, lowered to the caller's own
(`program-limits.md`). Returns a process handle, or a negative errno.

1. Rust (`check_spawn` in `rust/kernel/src/syscall_args.rs`) checks the
   numbers first: size (`-EINVAL` for 0, `-E2BIG` over 64 KiB), count
   (`-EINVAL` over 8), then that both ranges lie in the user window
   (`-EFAULT`).
2. The kernel copies the handle list, then the image, out of the caller's
   memory through the address space's checked copy (`-EFAULT` if a page is
   missing). The image goes into pages taken only for the call; they are
   wiped and given back before the call returns, whatever happened.
3. It then spawns as above. The passed handles move to the child.

The loading itself runs under the kernel's page tables, not the calling
program's: `address_space` only lets the kernel write a program's pages
while the kernel's root or that program's own root is active.
`starstruck_x64_spawn` switches with
`starstruck_x64_scheduler_enter_kernel_root` / `_leave_kernel_root`, which
keep interrupts off and the scheduler's record of the active root correct,
and switch back before the call returns. The image and handle list are
copied out of the caller's memory before the switch.

`spawn` returns a process handle (kind 2, rights `WAIT` and `KILL`) for the
child. `process_kill(handle)` (system call 10) ends a child that is still
running and is not the caller: the scheduler turns its task into a zombie
with the killed status, `STARSTRUCK_X64_SPAWN_KILLED_STATUS` (-9 as a u64),
whether it was ready, paused by the timer or asleep. It is then reaped as
usual: its handles close (its channel ends report `EPIPE` to the other
side), and a parent asleep in `process_wait` is woken and reads the killed
status. A child asleep in a channel receive is dropped from the waiter
table first. Killing a child that has already ended does nothing more and
returns 0. A copy of the handle made with only `WAIT` cannot kill.
`process_wait(handle, status_out)` (system call 9) stores the child's exit
status (a u64) and returns 0 once the child has ended, reaping it then if
the kernel has not yet. While the child runs, the caller sleeps: it asks to
be woken (`starstruck_x64_spawn_object_watch`), blocks, and the kernel's
reaper (`starstruck_x64_spawn_reap_exited`, run by the bootstrap loop) wakes
it once the child is finished; it then looks the handle up again and reads
the status. A sleeping program uses no processor time. Nothing else runs
between the check and the sleep, because kernel code is never paused, so a
child's end cannot be missed. If the kernel cannot put the caller to sleep,
it returns `-EAGAIN` as before. The status buffer
is checked before the child is touched, so a bad buffer never loses the
status. The child's task id stays inside the kernel.

A child record stays until both have happened: the child has been reaped
(by the parent's wait or by the kernel's reaper) and the last handle to it
is closed. Until then it holds only its two record pages; the child's
address space and stack are already gone. A child whose handles are all
closed while it runs keeps running and is freed when the kernel reaps it.
Process object ids carry the slot's generation, so an old handle can never
reach a later child in the same slot.

## Memory

Child records are not a fixed array in the kernel image. Each record (address
space, process descriptor and handle table, about 4.6 KB) takes two pages
from the physical memory manager when a child starts and gives them back when
it is reaped. With no child programs running, spawning costs only the 128-byte
spawner and about 3.4 KB of code.

## Next steps

1. Done (Dec 21, 2026): programs run after boot, the bootstrap loop reaps
   exited children, and the timer pauses a program that never yields
   (`cooperative-scheduler.md`).
2. Done (Dec 21, 2026): `process_wait` and channel receive both sleep.
3. Start programs from files on disk once Storage can hand the kernel a
   file, instead of only from an image in memory.
