# Task Lifecycle Core

## Status

The kernel has a fixed-capacity task lifecycle registry with round-robin selection of READY entries. It is a state-management primitive only. It does not switch CPU contexts, save register frames, allocate kernel or user stacks, own address spaces, run ring-3 code, or provide SMP synchronization.

## Task states

- FREE: registry slot is available.
- READY: eligible to be selected.
- RUNNING: the single task currently selected by the registry.
- BLOCKED: waiting for a future wake operation.
- ZOMBIE: terminated and awaiting explicit slot reclamation.

Allowed transitions are deliberately narrow:

- Creation: FREE -> READY.
- Dispatch: READY -> RUNNING.
- Yield: RUNNING -> READY.
- Block: RUNNING -> BLOCKED.
- Wake: BLOCKED -> READY.
- Exit: RUNNING -> ZOMBIE.
- External termination: READY/BLOCKED -> ZOMBIE.
- Reap: ZOMBIE -> FREE.

A RUNNING task cannot be externally terminated or reaped. It must leave the running state through the current-task API first. A task ID is monotonically assigned and is not reused when a slot is reaped.

## Scheduling semantics

The registry scans its fixed array in round-robin order and selects the next READY task. It refuses to select another task while one remains RUNNING. The caller must first yield, block, or terminate the current task. This keeps state transitions explicit and avoids implying that this registry performs a context switch.

The implementation is bounded to 32 entries, uses caller-owned static storage, and does not allocate memory. It is currently single-CPU and must be protected by a scheduler-level critical section before use from concurrent execution contexts.

## Cooperative context-switch primitive

A separately tested x86-64 cooperative context-switch primitive and initial kernel-task context builder now exist. Their ABI, stack requirements, and limitations are documented in [cooperative-context-switch.md](cooperative-context-switch.md). The primitive is not yet connected to this lifecycle registry.

## Kernel stack reservations

The virtual-address reservation layer for guarded kernel stacks is documented in [kernel-stack-reservation.md](kernel-stack-reservation.md). It reserves lower and upper guard extents but does not yet allocate frames or enforce unmapped guards.

## Deferred prerequisites

Before this becomes an executing scheduler, the kernel still needs:

1. Per-task saved kernel context and validated stack ownership.
2. Per-process address-space objects and isolated user mappings.
3. A context-switch assembly routine with ABI-preserving register handling.
4. Interrupt/preemption policy and scheduler locking.
5. User-fault termination and resource teardown.
6. Timer-driven scheduling only after interrupt and context-switch invariants are tested.

The lifecycle registry must not be treated as proof that user processes or multitasking are operational.
