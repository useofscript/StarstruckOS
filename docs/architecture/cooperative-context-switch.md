# Cooperative x86-64 Task Context

## Status

StarstruckOS now has a host-tested cooperative x86-64 context-switch primitive and a validated initial kernel-task context builder. The task lifecycle registry remains separate; no task manager path invokes this switch yet.

## Saved state and ABI

The switch preserves the System V AMD64 callee-saved general-purpose registers (RBX, RBP, and R12 through R15), the stack pointer, and the continuation instruction pointer. A resumed context continues immediately after the call that switched away from it.

New task contexts enter an assembly trampoline. The initial stack pointer is 8 modulo 16, matching the ABI at function entry. The trampoline aligns the stack before calling the task entry function, passes its argument in RDI, and forwards the return value to a required non-returning exit callback.

The C structure layout is guarded by compile-time offset assertions shared with the assembly implementation. Context validation checks the saved instruction pointer, stack bounds, stack-pointer alignment, and initial-versus-saved state.

## Required caller guarantees

- The caller owns and has mapped the complete stack range for the lifetime of the context.
- The currently executing stack bounds supplied to the switch routine must be exact.
- The next context must be initialized or previously saved by this implementation.
- Both contexts must execute in the same address space and at the same privilege level.
- The exit callback must not return.

The primitive does not allocate or free stacks, change CR3, enter ring 3, save floating-point/SIMD state, or switch interrupt policy. It is cooperative only and must not be called from an interrupt handler or treated as timer preemption.

## Deferred integration

Before using this primitive as a scheduler backend, StarstruckOS still needs kernel-owned stack allocation and teardown, task-to-context ownership, scheduler critical sections, a defined interrupt policy, address-space switching, and fault containment. SMP scheduling remains out of scope.