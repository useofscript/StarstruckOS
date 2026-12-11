# Physically Backed Kernel Stacks

## Allocation contract

A backed kernel stack combines the virtual reservation from `kernel_stack.c` with one PMM-owned physical frame for every usable page. Frames are mapped at the reservation's usable virtual addresses through the supervisor mapping API. These mappings are present, writable, and non-executable. Neither guard page is mapped.

Each mapped page is zeroed before the reservation is reported as successfully backed. The caller must ensure the supplied VMM root is active before calling the reserve function, because zeroing uses the newly mapped virtual addresses.

## Failure and release behavior

Allocation records each frame and its mapping state. If a later frame allocation or mapping fails, the implementation attempts reverse-order cleanup. If cleanup itself fails, the descriptor retains ownership state and can be passed to the release function again; it does not silently return the virtual reservation while frames or mappings remain.

Release is permitted only after the CPU has switched off the stack being released. It removes mappings before freeing their frames, and returns the virtual reservation only after every frame has been released.

## Synchronization and scope

The VMM mapping operations serialize their own page-table edits. The current PMM API has no internal lock, so callers must serialize PMM allocation/free operations against other PMM users. This change does not connect stack ownership to the task manager, perform context switching, enable preemption, or create user stacks.
