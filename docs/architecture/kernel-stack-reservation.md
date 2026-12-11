# Kernel Stack Reservation

## Current implementation

The kernel now has a bounded virtual-address reservation object for kernel-task stacks. Each reservation contains:

- One lower guard page.
- A contiguous usable stack extent, initially bounded to 4–64 pages (16–256 KiB).
- One upper guard page.

The range allocator reserves the entire extent so another allocation cannot occupy either guard. The stack descriptor exposes only the usable base and size to the context builder. Release validates the complete descriptor and exact range-allocation record before returning the extent.

## Important limitation

This layer reserves virtual addresses only. It does not allocate physical frames, install page-table mappings, or actively enforce the guard pages. The two guard pages are not to be mapped when physical backing is added. Until that mapping layer exists, this must not be treated as a usable protected task stack.

## Required next integration

1. Allocate one PMM frame for each usable stack page.
2. Map only the usable pages as supervisor RW/NX; leave both guard pages absent.
3. Zero backing through a verified mapping before publishing the stack.
4. Roll back mappings, frames, and the virtual reservation transactionally on failure.
5. Store stack ownership with the task and release it only after execution has switched away from that stack.
6. Add guard-fault tests and runtime validation before connecting stacks to the scheduler.

Stacks are kernel-only. User stacks require a separate address-space and permission design.
