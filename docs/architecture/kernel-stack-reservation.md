# Kernel Stack Reservation and Backing

## Virtual layout

Each kernel stack reserves a bounded virtual extent containing one lower guard page, 4–64 usable pages (16–256 KiB), and one upper guard page. The range allocator owns the complete extent, preventing unrelated allocations from occupying either guard.

## Physical backing

The backed-stack layer allocates one PMM frame per usable page and maps it at the corresponding usable virtual address through the supervisor-only page mapper. The mappings are present, writable, and non-executable. Both guard pages remain absent from the page tables. Every usable page is zeroed before a successful reservation is returned.

The supplied VMM root must be active before backing is created because the zeroing pass writes through the newly mapped virtual addresses. The PMM currently has no internal lock; callers must serialize PMM allocation and release against other PMM users.

## Failure handling and lifetime

The descriptor records allocation and mapping state independently for every page. A partial allocation or mapping failure triggers reverse-order cleanup. If cleanup itself fails, the descriptor retains ownership information so release can be retried instead of freeing the virtual range while backing remains.

A stack may be released only after execution has switched away from it. Release removes each mapping before returning its physical frame, then releases the virtual reservation only after all pages are reclaimed.

## Current limitations

This is a backing primitive, not scheduler integration. Task creation does not yet own these stacks, context switching is still cooperative, and no timer preemption is enabled. User-mode stacks require separate address-space and permission handling.
