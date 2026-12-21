# Cooperative Scheduler and Context-Switch Contract

## Status

The repository contains a bounded task lifecycle registry, resource-owning task runtime, guarded PMM-backed kernel stacks, and a cooperative x86-64 context-switch primitive. These pieces are connected to the UEFI kernel through a single foreground desktop event task. The bootstrap context remains the idle/wakeup context; the desktop task blocks when its input queues are empty, and the bootstrap wakes it after keyboard or pointer input arrives. This is the first runtime scheduler integration, not general-purpose desktop multitasking. The legacy BIOS kernel remains a separate 32-bit demonstration. The scheduler also updates the TSS RSP0 to the destination task stack before each switch and restores the validated bootstrap stack on return.

## Required execution model

The scheduler is single-CPU, cooperative, kernel-mode only, and non-preemptive. Tasks may run in the kernel root or in a private address space that shares the kernel PML4 entries; all tasks still execute at ring 0. A kernel task runs until it explicitly yields, blocks, or exits. The one exception is a user program interrupted by the timer in ring 3 (see Timer preemption of user programs below).

All scheduler and task-runtime mutations are serialized on the single CPU and may be called only from bootstrap or normal task context, never from an interrupt handler, except `starstruck_x64_scheduler_timer_tick` from the timer interrupt of a ring-3 program. The current IRQ handlers only enqueue keyboard/pointer input or update diagnostic tick counters; they do not access scheduler state, task records, PMM, or VMM. The scheduler saves IF and disables maskable interrupts while it changes task state, updates TSS RSP0, changes CR3, and switches stacks. A resumed task restores its saved IF state; a newly started task acknowledges the outgoing stack before enabling interrupts. Timer-driven scheduling applies only to user programs.

## Timer preemption of user programs

Kernel tasks stay cooperative. A user program (a task bound to a user
process, running ring-3 code) is also paused by the timer, so a program that
never yields cannot keep the processor:

- After the timer interrupt is acknowledged, the IRQ path calls
  `starstruck_x64_scheduler_timer_tick(scheduler, interrupted_user)` with
  `interrupted_user` set only when the saved frame is from CPL3. Kernel code,
  including system calls, kernel-root sections (interrupts off) and kernel
  tasks such as the desktop, is never paused here.
- The scheduler counts ticks for the task it finds running. After
  `STARSTRUCK_X64_SCHEDULER_SLICE_TICKS` (2) ticks in a row, 10 to 20 ms of
  the 100 Hz timer, it pauses that task: the task stays ready and the
  processor goes back to the bootstrap context, which polls input, wakes the
  desktop and runs the next ready task in turn. The task resumes inside the
  interrupt handler, which then returns to ring 3 with `IRETQ`. The count
  starts again when a tick finds a different task, and after each pause.
  `preemptions` counts pauses for diagnostics.
- The task's kernel stack holds the interrupt frame while it is paused; the
  context switch already saves each task's FP/SIMD state, so a paused
  program's registers come back intact.
- The kernel turns preemption on in its boot smoke (`run_user_preemption_smoke`):
  a program that spins until a second program writes to their shared page
  can only finish if the timer pauses it (the second program yields once
  first, so the spinner is running whichever starts first).

## Programs after startup

The bootstrap loop that wakes the desktop also runs user programs once
startup is over (`kernel.c`, the loop after the desktop starts):

- Each pass it cleans up programs that ended (`starstruck_x64_spawn_reap_exited`),
  wakes the desktop if input is waiting and the desktop is blocked, and calls
  `run()` while any program is alive. `run()` picks the next ready task in
  round-robin order, so the desktop and programs take turns.
- It halts only when no input is waiting and no program is alive, so the idle
  machine still uses no processor time. A program that yields or is paused
  by the timer comes back to this loop, which therefore runs at least once
  per slice even when programs are busy (USB input is polled here).
- The kernel starts one small built-in program beside the desktop
  (`start_after_boot_program`, from `spawn_smoke_image.S`): it yields 8 times
  and exits with 0x5A, and the loop reports its end. A program that cannot
  start is reported and does not stop the desktop.
- A program in `process_wait` sleeps (it is blocked, not ready) until the
  loop's reaper finishes its child and wakes it. When programs are alive but
  none is ready, the loop halts until the next interrupt instead of
  spinning. Channel receive sleeps the same way until a message arrives or
  the other end closes (`ipc-channels.md`).

The rest of this document describes the cooperative core that this builds on.

## Bootstrap context

The initial execution context is not an ordinary allocated task. It is the bootstrap context whose stack was established by the kernel entry path. The UEFI kernel validates the active stack bounds against boot metadata, initializes a dedicated bootstrap context descriptor, and keeps it outside the task-slot array. The context-switch routine also verifies that the live RSP lies inside the supplied range. The bootstrap context is the idle/wakeup path when no task is runnable; it is never passed to task reaping.

## Switching protocol

A scheduler switch is a two-phase operation:

1. **Choose:** identify a READY task that is not still marked execution-active. Do not select the outgoing task again merely because its lifecycle state became READY during yield.
2. **Switch:** save the outgoing context and transfer to the selected context. The destination may be an initial task trampoline or a previously saved continuation.
3. **Acknowledge:** only after execution has resumed on the destination stack may the scheduler mark the outgoing task switched-off.
4. **Reclaim:** only a ZOMBIE task with execution ownership cleared may be reaped. Stack unmapping and PMM release occur from a different stack.

The runtime selector now passes all execution-active task IDs to the lifecycle manager's exclusion-aware round-robin selector. READY tasks remain ineligible until `starstruck_task_runtime_mark_switched_off()` acknowledges that execution has moved to another stack. If no eligible task exists, selection fails without changing task state; the scheduler must use its idle context. The current explicit switched-off acknowledgement is a caller contract, not hardware proof.

## Yield, block, and exit

- **Yield:** save the current task context, transition it to READY, and choose another eligible context. If no other task is eligible, enter the idle context rather than selecting the still-active outgoing stack.
- **Block:** transition to BLOCKED and switch to another eligible task or idle context. A wake operation may make it READY, but it must not make its stack eligible until the previous switch has completed.
- **Exit:** transition to ZOMBIE and never resume the task. Switch to another task or idle context, acknowledge the outgoing stack from the destination context, then enqueue or perform deferred reaping.
- **Bootstrap return:** the bootstrap context may resume after a task yields. It is not a task slot and is never reaped by task-runtime APIs.

## Privilege-transition stack

The scheduler can bind a TSS and update RSP0 to the stack of the context it is about to enter. The UEFI kernel configures this after scheduler initialization:

- The bootstrap context uses the validated boot stack top.
- Before switching to a task, the scheduler sets RSP0 to that task's guarded kernel-stack top.
- Before returning to bootstrap, it restores RSP0 to the bootstrap stack top.
- Host tests verify the TSS value on initial task entry, task-to-task yield/resume, block/wake, task exit, and bootstrap return.

This is preparation for ring-3 transitions, not user-mode support. The IDT gates remain DPL0, no syscall vector is exposed, and all current tasks execute in ring 0. A future user-entry trampoline must abandon its ordinary C call frames and enter ring 3 with a clean kernel stack; otherwise a later privilege transition could overwrite the suspended launch frames.

## Address-space switching

The scheduler can bind a kernel task to a validated starstruck_address_space:

- The scheduler is configured with the runtime kernel VMM and verifies that its root matches the active CR3 before enabling switching.
- starstruck_x64_scheduler_create_in_address_space validates and retains the address space, creates the task's guarded kernel stack, then revalidates the shared kernel mappings before attaching the task.
- A task stack, including both guard pages, must remain outside the reserved user window and within one shared kernel PML4 slot. The address-space root must share that PML4 entry with the kernel root so the outgoing and incoming kernel stacks remain mapped during CR3 changes.
- Before a switch, the scheduler validates the destination address space, updates TSS RSP0, disables maskable interrupts, and loads the destination CR3. Kernel tasks and the bootstrap context restore the kernel root. CR3 is reloaded only when the root changes.
- Reaping releases the task's address-space reference, or destroys the address space if that task held the final reference, only after execution has moved off its stack and the kernel root is active.
- Host tests simulate the active CR3 value; the privileged CR3 instructions are compiled only into the freestanding kernel.

The kernel stack arena's PML4 entry must already be part of the shared kernel mappings when an address space is created. The current kernel heap/stack arena is established before user address spaces are created. If a task stack cannot be proven shared, creation fails rather than switching to an address space with an unmapped kernel stack.

This supports kernel-mode tasks with separate page-table roots. It does not launch ring-3 code, install a user-callable IDT gate, or dispatch syscalls.

## Context state and ABI

The existing assembly switch preserves the SysV x86-64 callee-saved general-purpose registers and continuation RSP/RIP. Before production use, the scheduler must also establish:

- A documented stack alignment contract at every switch boundary.
- A kernel-only interrupt policy that prevents interrupt handlers from observing half-updated scheduler state.
- A defined policy for DF and other relevant RFLAGS bits.
- FPU/SSE/AVX state handling before any task is permitted to use those facilities; alternatively, compile and enforce a strictly integer-only task ABI until that support exists.
- A guard against switching while holding allocator or VMM locks.
- A defined idle context and behavior when no READY task exists.

The current context-switch assembly does not save SIMD/FPU state, change privilege level, or provide preemption. The scheduler now updates TSS RSP0 and changes CR3 for address-space-bound kernel tasks, but does not yet launch ring-3 code or dispatch syscalls. The kernel build currently disables SSE/MMX for the freestanding x86-64 objects; retain that restriction until state management is implemented.

## Scheduler regression coverage

Host tests cover bootstrap/task round trips, task-to-task yield/resume, block/wake, exit/reap ordering, guarded-stack accounting, and per-task TSS RSP0. Address-space scheduler tests cover kernel-root/private-root transitions and address-space reference cleanup. The UEFI/QEMU boot smoke test executes a temporary kernel task under a private CR3 root, verifies the hardware CR3 and TSS RSP0 from inside that task, then returns to the kernel root and destroys the address space before starting the desktop task.

## Implemented scheduler core

The scheduler owns the bootstrap context and task-runtime transitions. It supports kernel task creation, address-space-bound kernel task creation, cooperative yield, blocking/waking, returning to the bootstrap context when no task is runnable, and deferred reaping from the bootstrap context. A single global scheduler instance is enforced because the implementation is single-CPU and uses one active scheduler pointer. The bootstrap context serves as the idle context; there is no separate idle task. The UEFI kernel activates it for one foreground desktop event task, which continues to use the kernel root. Before desktop startup, a boot-time smoke task switches to a private kernel address space and verifies the hardware CR3 and TSS stack, then safely returns to the kernel root. General user-mode execution and syscall entry remain unimplemented.

A task's first-entry trampoline acknowledges the previous stack switch before calling the task entry. A resumed task acknowledges the outgoing task after its saved context resumes. Task exit transitions to ZOMBIE and switches away permanently. If a validated context switch unexpectedly fails after a lifecycle transition, the scheduler traps rather than continuing with inconsistent execution ownership.

## Explicitly out of scope

- Timer preemption of kernel tasks, SMP, user-mode tasks, syscall entry, signals, priorities, real-time scheduling, and FPU context switching.
- Multiple concurrent desktop services, background jobs, and general-purpose task scheduling.
- Claiming the graphical desktop is bootable.

## Implementation sequence

1. ~~Add an execution-aware READY candidate selector that excludes stacks still active on the CPU.~~ Implemented in the task manager/runtime; integration still requires a real scheduler and idle context.
2. ~~Add a validated bootstrap context using actual kernel stack bounds.~~ Implemented using the v4 boot handoff and the live kernel RSP check; the descriptor is initialized separately from task slots.
3. ~~Implement a scheduler-owned switch routine and bootstrap fallback.~~ Implemented as a standalone cooperative scheduler core; kernel activation remains pending.
4. ~~Add a bootstrap idle path and deferred zombie reaping.~~ The validated bootstrap context is used as the idle path, and zombie reaping is restricted to that context.
5. ~~Add deterministic host tests for scheduler state transitions and real assembly switches.~~ Host tests cover task-to-task switching, yield, block/wake, bootstrap return, and reaping.
6. ~~Connect the scheduler to the kernel boot path after defining interrupt ownership and a race-free idle/wakeup path.~~ The desktop event loop now runs as a cooperative task; IRQ handlers only enqueue input, and the bootstrap context performs wakeup and idle handling.
7. ~~Bind TSS RSP0 and CR3 to the selected task context.~~ TSS stack updates and address-space CR3 switching are implemented; host tests verify task-to-task and bootstrap transitions.
