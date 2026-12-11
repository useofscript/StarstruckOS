# Task Runtime Resource Ownership

## Status

The task runtime now composes the fixed-capacity lifecycle registry with an initialized x86-64 cooperative context and an owned, physically backed guarded kernel stack. Each non-FREE task slot owns its stack frames and context until the task is reaped.

## Creation

Creation performs a bounded sequence:

1. Allocate a lifecycle task ID in READY state.
2. Reserve a virtual stack with lower and upper guard pages.
3. Allocate one PMM frame for each usable stack page.
4. Map usable pages supervisor-only, writable, and non-executable.
5. Zero the mapped stack pages.
6. Build and validate the initial cooperative context.
7. Return the task ID only after all resources are owned and valid.

If creation fails, it attempts reverse-order cleanup. If cleanup cannot complete, the task remains ZOMBIE with its ownership record intact; the returned task ID identifies the resource that must be retried through the runtime reaper.

## Reaping and lifetime

A task must first leave RUNNING state. The runtime reaper refuses to reclaim a RUNNING task, unmaps and frees the stack backing, clears the saved context, and only then returns the lifecycle slot to FREE. A failed unmap or PMM release preserves the ownership record for a retry.

The caller must ensure a terminated task is no longer executing on its stack before reaping. The lifecycle state check prevents reaping the registry's current RUNNING task, but this resource layer does not itself perform a context switch or prove that the CPU has left a stack.

## Current limitations

- The task runtime is single-CPU and requires external serialization.
- Selection and lifecycle transitions update metadata only; they do not switch CPU contexts.
- Contexts share the current address space and privilege level.
- There is no user-mode task execution, preemption, scheduler lock, or fault containment.
- The supplied VMM root must be active because stack backing zeroes memory through its virtual mappings.
- The PMM currently has no internal lock; callers must serialize allocation and release.
- Reap must be invoked from a different stack after a real task exit path is connected.

The next scheduler integration must switch away from a terminating task before invoking the reaper. It must also define the bootstrap context, interrupt-state policy, and deferred-reap queue before enabling timer-driven scheduling.
