# User-mode execution readiness

## Current state

StarstruckOS has validated user address spaces, user-page permission checks,
W^X sealing, bounded user-memory copy helpers, sanitized IRETQ frame builders,
user-process launch descriptors, per-task CR3/TSS RSP0 switching, validated
user-fault records, and a scheduler handoff that permanently terminates a
faulted task in a private address space.

The live exception path now captures a validated CPL3 fault and hands the
faulting task to the scheduler. The task is switched off before its kernel
stack or address space can be reclaimed.

These pieces do **not** constitute a runnable user process. The scheduler's
task trampoline still invokes a kernel C entry point. No production path
constructs a runnable user task or executes the user IRETQ frame. Ring-3
execution remains disabled.

## Preconditions before enabling CPL3

The kernel must not enable user execution until all of the following are
implemented and covered by host tests plus a UEFI smoke test:

1. **Owned process/task binding**
   - A scheduler task must own one immutable user-process descriptor.
   - The descriptor's address-space reference, task's address-space reference,
     kernel stack, and any user-frame allocations must have explicit ownership.
   - Reaping must release each reference exactly once and only after the task
     is switched off.
   - Failure at any construction stage must roll back all acquired resources.

2. **A dedicated privilege-transition trampoline**
   - Validate the descriptor and active private CR3 immediately before entry.
   - Build the five-word IRETQ privilege frame on the task's kernel stack.
   - Enter with the configured ring-3 code/data selectors and sanitized RFLAGS.
   - Never return through the kernel task-start trampoline.
   - Keep the task's TSS RSP0 pointed at its own guarded kernel stack.

3. **A syscall ABI and controlled return path**
   - Use a DPL3 interrupt gate for the initial syscall ABI (proposed vector
     `0x80`) so entry uses the already-configured TSS RSP0 stack.
   - Use `RAX` for the syscall number, `RDI, RSI, RDX, R10, R8, R9` for
     arguments, and `RAX` for the result.
   - Return to user mode only through the validated interrupt frame and
     `IRETQ`; do not introduce `SYSRETQ` until its canonical-address and
     RFLAGS constraints are separately implemented.
   - Reject unknown syscall numbers and invalid user frames. Kernel-origin
     exceptions remain fatal.
   - User pointers must be copied through the bounded, pinned user-copy
     interfaces; never dereference a user-supplied pointer directly.

4. **Per-task extended processor state**
   - Save and restore FPU/SSE state across every task switch that can occur
     while a user task is suspended in a syscall.
   - Detect and validate CPU XSAVE/OSXSAVE support and the enabled XCR0 mask,
     or use a rigorously sized FXSAVE/FXRSTOR fallback.
   - Initialize each task's state and prevent one task from observing another
     task's register contents.
   - Do not permit user mode while the scheduler only preserves the current
     integer callee-saved context.

5. **Fault and interrupt containment**
   - Keep user exceptions on the task's TSS RSP0 stack and route validated
     faults through the non-returning scheduler handoff.
   - Do not assign a shared IST stack to ordinary user exceptions or syscalls;
     IST is selected regardless of the interrupted CPL and can be unsafe for
     nested events without per-event stack design.
   - Validate vector, selectors, RIP, RSP, RFLAGS, task identity, and active
     address space before acting on a user frame.
   - Ensure asynchronous IRQ handlers cannot accidentally resume a faulted
     task or reclaim its active stack.

6. **A minimal user-mode smoke test**
   - Map a dedicated user code page RX and stack page RW/NX; keep W^X enforced.
   - Start a tiny ring-3 test program that invokes a harmless syscall, verifies
     the return value, then deliberately faults in a separate test phase.
   - Verify syscall return to CPL3, user-fault capture, task termination,
     switch-off acknowledgement, kernel CR3/TSS restoration, and complete
     resource reclamation.
   - Keep the desktop task alive throughout the test.

## Proposed syscall contract

The first ABI should be deliberately small:

| Number | Name | Initial behavior |
|---:|---|---|
| 0 | `exit` | Terminate the current user task; never return. |
| 1 | `write` | Copy a bounded user buffer into a kernel-owned buffer, then write only to an explicitly selected kernel output sink. |
| 2 | `yield` | Cooperatively yield and resume through the saved interrupt frame. |

The syscall dispatcher should be a host-testable C module independent of IDT
setup. The architecture entry stub should only normalize/save the frame and
call that dispatcher. Syscall-specific argument validation and user-memory
copying belong in the dispatcher or narrowly scoped helpers, not in assembly.

## Current implementation boundary

Until the prerequisites above are met:

- Do not set DPL3 on any IDT gate.
- Do not add a user-entry IRETQ to the live boot path.
- Do not create user tasks from desktop startup.
- Keep the existing kernel-only desktop scheduler and fault-termination
  infrastructure operational.
- Treat user-process descriptors as validated launch metadata only.
