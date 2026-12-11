# Task Lifecycle Core

## Status

The kernel has a fixed-capacity task lifecycle registry and a resource-owning task runtime. The runtime associates each task slot with an initialized cooperative x86-64 context and a physically backed guarded kernel stack. It still does not execute a context switch, own an address space, run ring-3 code, or provide SMP synchronization. See [task runtime resource ownership](task-runtime.md).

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

A separately tested x86-64 cooperative context-switch primitive and initial kernel-task context builder now exist. The task runtime uses the context builder and owns each stack backing. Their ABI, stack requirements, and limitations are documented in [cooperative-context-switch.md](cooperative-context-switch.md) and [task-runtime.md](task-runtime.md). The assembly switch is not yet invoked by the lifecycle runtime.

## Kernel stack reservations

The guarded kernel-stack layer reserves lower and upper guard extents, allocates PMM frames for usable pages, and maps them supervisor-only, writable, and non-executable. See [kernel-stack-reservation.md](kernel-stack-reservation.md).

## Deferred prerequisites

Before this becomes an executing scheduler, the kernel still needs:

1. Invoke the tested context-switch primitive from a scheduler and define the bootstrap context.
2. Add scheduler critical sections and a defined interrupt-state policy.
3. Add per-process address-space objects and isolated user mappings.
4. Add user-fault termination and safe user-resource teardown.
5. Add deferred task reaping from a different stack after a task exits.
6. Enable timer-driven scheduling only after interrupt and context-switch invariants are tested.

The lifecycle registry must not be treated as proof that user processes or multitasking are operational.
