# User-mode execution readiness

## Current state

StarstruckOS has validated user address spaces, user-page permission checks,
W^X sealing, bounded user-memory copy helpers, sanitized IRETQ frame builders,
user-process launch descriptors, scheduler-owned process/task bindings,
per-task CR3/TSS RSP0 switching, XSAVE/FXSAVE-backed x87/SSE/AVX task state,
validated user-fault records, and a scheduler handoff that permanently
terminates a faulted task in a private address space.

The live exception path now captures a validated CPL3 fault and hands the
faulting task to the scheduler. The task is switched off before its kernel
stack or address space can be reclaimed.

These pieces do **not** constitute a runnable user process. The scheduler can now bind a validated process descriptor to a kernel task,
retain the private address space, and release the binding only after the task
has switched off and been reaped. The scheduler's task trampoline still invokes
a kernel C entry point. No production path executes the user IRETQ frame.
Ring-3 execution remains disabled.

## Preconditions before enabling CPL3

The kernel must not enable user execution until all of the following are
implemented and covered by host tests plus a UEFI smoke test:

1. **Owned process/task binding**
   - Implemented baseline: a scheduler task records its bound user-process
     descriptor, and the descriptor records the scheduler/task identity.
   - The process cannot be destroyed through its lifecycle API while bound.
     The process and scheduler each hold an explicit address-space reference.
   - Scheduler reaping releases the task's address-space reference and kernel
     stack only after switch-off acknowledgement, then clears the process
     binding. Construction failures must continue to roll back every resource.
   - Implemented baseline: address-space execution bindings freeze allocate,
     unmap, seal, and destroy operations while a process is scheduler-bound.
     Bounded copy-from-user/copy-to-user operations remain available without
     changing mapping topology.
   - The scheduler now retains a launch-descriptor snapshot and compares it
     with the live descriptor, then revalidates mappings, before each task
     dispatch/resume. A mismatch fails closed.
   - The descriptor is still a public kernel structure, so this detects rather
     than prevents arbitrary kernel writes. Before CPL3, move launch fields
     behind an opaque lifecycle API and define pinning for all user pages
     referenced by the initial frame or future execution metadata.

2. **A dedicated privilege-transition trampoline**
   - Implemented baseline: a non-returning assembly `IRETQ` trampoline consumes
     the validated five-slot frame, loads user DS/ES/FS/GS selectors, clears
     FS/GS base MSRs, and starts with zeroed general-purpose registers.
   - A C preflight validates the process snapshot, private CR3, task context,
     execution binding, and TSS RSP0 immediately before entry.
   - User-task execution begins below a reserved 8 KiB top-of-stack region;
     TSS RSP0 points to that reserved region for privilege-changing interrupts.
     This keeps user interrupt/syscall frames away from the suspended entry
     stack.
   - Still required: wire the trampoline to a real user task only after the
     DPL3 syscall gate and UEFI ring-3 smoke path are ready. No current boot
     path invokes the trampoline.

3. **A syscall ABI and controlled return path**
   - Implemented baseline: a host-testable C dispatcher for vector `0x80`
     with `exit`, bounded `write`, and cooperative `yield`.
   - The dispatcher validates CPL3 selectors, RFLAGS, current task identity,
     process snapshot, active private CR3, executable RIP, and writable RSP.
   - `write` copies through the bounded address-space helper and uses an
     injected kernel output callback. Unknown calls and invalid arguments
     return negative errno values.
   - Implemented groundwork: a tested descriptor builder emits a present DPL3
     interrupt gate (`0xEE`) for a canonical handler and validates the IST index.
     It leaves the destination unchanged on invalid input.
   - Still required: install the gate only after an assembly entry stub and
     kernel dispatch bridge are connected, then validate the normalized frame
     and controlled `IRETQ` return path in UEFI/QEMU. The helper is not called
     by the live IDT setup, so vector `0x80` remains DPL0/unavailable to CPL3.
     Do not introduce `SYSRETQ` until its canonical-address and RFLAGS
     constraints are separately implemented.
   - User pointers must be copied through bounded, pinned user-copy interfaces;
     never dereference a user-supplied pointer directly.

4. **Per-task extended processor state**
   - Implemented baseline: eager FXSAVE/FXRSTOR fallback or XSAVE/XRSTOR for
     x87/SSE and optionally AVX, with CPUID validation and a bounded aligned
     per-task area.
   - Before CPL3, extend tests to exercise the actual UEFI-enabled AVX path and
     establish an interrupt/exception policy for handlers that might use SIMD.
   - Do not enable AVX-512 or other XCR0 components until their layout and
     per-task storage are explicitly supported.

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

The syscall dispatcher is implemented as a host-testable C module independent
of IDT setup. A pure IDT descriptor builder now covers the DPL3 gate encoding,
but it is intentionally not installed. The architecture entry stub should
only normalize/save the frame and call that dispatcher. Syscall-specific argument validation and user-memory
copying belong in the dispatcher or narrowly scoped helpers, not in assembly.

## Current implementation boundary

Until the prerequisites above are met:

- Do not set DPL3 on any IDT gate.
- Do not add a user-entry IRETQ to the live boot path.
- Do not create user tasks from desktop startup.
- Keep the existing kernel-only desktop scheduler and fault-termination
  infrastructure operational.
- Treat user-process descriptors as validated launch metadata only.
