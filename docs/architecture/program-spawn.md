# Starting programs with handles ("spawn")

Status: the kernel can start a program from a static ELF image and move
handles into it (`kernel/x86_64/program_spawn.{h,c}`, Dec 21, 2026). The
boot smoke "spawn with handles" uses it. Programs cannot call it yet; a
system call for that is the next step.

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

## Memory

Child records are not a fixed array in the kernel image. Each record (address
space, process descriptor and handle table, about 4.6 KB) takes two pages
from the physical memory manager when a child starts and gives them back when
it is reaped. With no child programs running, spawning costs only the 128-byte
spawner and about 3.4 KB of code.

## Next steps

1. A `spawn` system call: a program passes an ELF image from its own memory
   and a list of its handles, so programs can start helpers and connect to
   them without the kernel doing it for them.
2. Let a parent learn when its child exits (for example through a channel or
   a wait call), instead of only the kernel reaping children.
