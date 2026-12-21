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

A controlled boot-time user process now exercises the initial CPL3 path. The
kernel creates a private address space with an RX code page and RW stack,
enters through the validated IRETQ trampoline, performs `write` and
`yield`, resumes, exits with a status code, and is reaped before desktop
startup continues. The UEFI boot test verifies the user-written output and
the post-cleanup success marker.

This is a fixed self-test, not a general executable loader or application
environment. User-mode support remains limited to the initial syscall ABI and
the controlled boot smoke process.

## Remaining work before general user applications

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
   - Implemented baseline (Dec 14, 2026): the launch fields are private.
     `struct starstruck_x64_user_process` in `user_process.h` is now opaque
     storage; its layout lives in `user_process_state.h`, which only
     `user_process.c`, `user_entry.c` and host tests may include
     (`make test-x64-user-process-private` enforces this). Launch code uses
     `starstruck_x64_user_process_is_prepared` and
     `starstruck_x64_user_process_adopt_owned_stack` instead of touching
     fields. The descriptor's size is unchanged and the entry preflight still
     reads fields directly, so this adds no memory or hot-path cost. Kernel code can still write the bytes through a raw pointer, so
     the snapshot comparison stays as the detection layer.
   - Implemented baseline (Dec 14, 2026): execution pins. Binding a process
     to a scheduler task pins the frames behind the initial frame's code page
     (the page holding the entry RIP, checked read+execute) and stack page
     (the page holding the first slot below RSP, checked read+write) through
     `starstruck_address_space_pin_user_page`. Unbinding checks both pins are
     still present before dropping them, and refuses (leaving the binding in
     place) if either is missing. While pinned, the PMM refuses to free the
     frames and the address space refuses to unmap or destroy them, so they
     stay put even on a path that skipped the topology freeze. Pins live in
     the existing per-frame PMM counters: no new memory, and bind/unbind run
     once per process, so dispatch and syscalls are unchanged. Future
     execution metadata (thread-local storage, signal frames) should pin its
     pages through the same API.

2. **A dedicated privilege-transition trampoline**
   - Implemented and exercised by the boot smoke: a non-returning assembly
     `IRETQ` trampoline consumes the validated five-slot frame, loads user
     DS/ES/FS/GS selectors, clears FS/GS base MSRs, and starts with zeroed
     general-purpose registers.
   - A C preflight validates the process snapshot, private CR3, task context,
     execution binding, and TSS RSP0 immediately before entry.
   - User-task execution begins below a reserved 8 KiB top-of-stack region;
     TSS RSP0 points to that reserved region for privilege-changing interrupts.
     This keeps syscall frames away from the suspended entry stack.

3. **A syscall ABI and controlled return path**
   - Implemented and exercised: the DPL3 vector-`0x80` gate, normalized
     assembly entry stub, and C dispatcher for `exit`, bounded `write`, and
     cooperative `yield`.
   - The dispatcher validates CPL3 selectors, RFLAGS, current task identity,
     process snapshot, active private CR3, executable RIP, and writable RSP.
   - `write` copies through the bounded address-space helper and uses a kernel
     debug-output callback. Unknown calls and invalid arguments return
     negative errno values.
   - The syscall table and the numeric `write` argument checks now live in
     `no_std` Rust (`rust/kernel/src/syscall_args.rs`); the C dispatcher keeps
     the live-state checks and the user copy. See `syscall-abi.md`.
   - Syscall returns use the validated `IRETQ` frame. `SYSRETQ` remains
     disabled until its canonical-address and RFLAGS constraints are separately
     implemented.
   - User pointers must be copied through bounded, pinned user-copy interfaces;
     never dereference a user-supplied pointer directly.

4. **Per-task extended processor state**
   - Implemented baseline: eager FXSAVE/FXRSTOR fallback or XSAVE/XRSTOR for
     x87/SSE and optionally AVX, with CPUID validation and a bounded aligned
     per-task area.
   - A paired CPL3 smoke now gives two user tasks inverse YMM0/YMM1 patterns, has them yield to each other, and verifies each task's AVX state after resumption. The UEFI test uses QEMU's `max` CPU model and requires the AVX isolation success marker. This validates cooperative task switching, not timer preemption. Kernel interrupt/exception handlers remain GPR-only under the compiler policy in `xstate-context.md`; any future handler that uses FP/SIMD must add explicit interrupt-context preservation and nested-event handling.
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
   - A boot-time user `#PF` smoke now verifies the recorded task ID, vector,
     CR2 address, user RIP/RSP, selector state, not-present user-read error
     bits, kernel-CR3 restoration, and deferred task/address-space reclamation.
     A controlled user IRQ-return smoke now enables only PIT IRQ0 while a fixed CPL3 task runs with IF set. The IRQ common path validates the saved user frame and redirects this test-only frame to a designated user-mode exit continuation. IRETQ must restore CPL3 before that continuation can issue its exit syscall; the test then verifies task reaping and private address-space reclamation. This is not timer preemption.

6. **Broader user-mode validation**
   - Implemented boot smoke: map a dedicated user code page RX and stack page
     RW/NX; enter CPL3; invoke `write`, `yield`, and `exit`; verify exit
     status, task reaping, address-space cleanup, and continued boot into the
     desktop startup path.
   - Implemented separately: an intentional user read from an unmapped address
     verifies `#PF` capture, task termination, switch-off acknowledgement,
     resource reclamation, and continued boot.
   - Implemented boot smokes: user IRQ return to CPL3 and paired user-mode AVX
     state isolation across cooperative task yields. Timer preemption of user
     programs now has its own boot smoke (see `cooperative-scheduler.md`).

## Proposed syscall contract

The first ABI should be deliberately small:

| Number | Name | Initial behavior |
|---:|---|---|
| 0 | `exit` | Terminate the current user task; never return. |
| 1 | `write` | Copy a bounded user buffer into a kernel-owned buffer, then write only to an explicitly selected kernel output sink. |
| 2 | `yield` | Cooperatively yield and resume through the saved interrupt frame. |

The syscall dispatcher remains a host-testable C module, and the live
vector-`0x80` entry stub normalizes/saves the frame before calling it.
Pure syscall decoding and argument validation live in `no_std` Rust
(`syscall_args.rs`); checks that need live kernel state and user-memory
copying stay in the dispatcher or narrowly scoped helpers, never in assembly.

## Current implementation boundary

The fixed ring-3 boot smoke is enabled and tested. Outside that self-test:

- Do not add other DPL3 IDT gates or expose additional syscall numbers.
- Do not add general user application launch or filesystem-backed executable
  loading until process ownership, resource limits, and fault handling are
  complete.
- Keep SMP disabled; only user programs are paused by the timer.
- Do not introduce `SYSRETQ` without separate canonical-address and RFLAGS
  validation.
- Keep the existing kernel-only desktop scheduler operational.
