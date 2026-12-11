# User Address Spaces and Memory Lifetime

## Status

The kernel currently has one global runtime VMM rooted at the CR3 value captured during kernel initialization. Its page-table pool is identity mapped, and the VMM can create supervisor and user leaf mappings. The PMM tracks per-frame mapping references and transient pins; VMM map/unmap operations update mapping references. The VMM can validate user ranges, pin all frames in a range with rollback on partial failure, and perform bounded caller-buffer copy-in/copy-out without allocating memory.

There is not yet a process abstraction, a per-process address-space object, a scheduler, a syscall entry path, a mapping-lock implementation, user-copy fault recovery, or concurrent address-space teardown. The copy helpers dereference the validated user virtual range after pinning; callers must prevent concurrent unmapping for the full copy. They are not a complete fault-contained user-copy boundary and must not yet be exposed to untrusted ring-3 code.

## Address-space object

Before the first untrusted ring-3 process is launched, introduce an explicit address-space object with at least:

- A physical CR3 root and a kernel-accessible mapping for its root page.
- Ownership metadata for every page-table page allocated to the address space.
- A bounded user virtual-range allocator and a record of user mappings.
- A mapping lock that serializes page-table walks, map/unmap operations, and pin acquisition.
- A lifetime reference count so an address space cannot be destroyed while a process, thread, or temporary operation still references it.
- A TLB generation number and the CPU set that may have cached translations, once SMP support exists.

Do not pass raw CR3 values supplied by user mode into page-table walkers. A walker must receive a trusted address-space object whose root and owned page-table pages were created or validated by the kernel.

## Kernel and user mapping policy

- Define one documented user/kernel virtual-address split and reject non-canonical or out-of-policy ranges before walking page tables.
- Keep kernel mappings supervisor-only at every paging level. A user mapping must never make a kernel page accessible by setting a shared ancestor's user bit.
- Share only explicitly designated kernel mappings between address spaces. User mappings and page-table pages remain private to their owning address space.
- Map user code read-only and executable, user data read/write and non-executable, and stacks read/write and non-executable. Enforce W^X; do not create writable-executable user mappings.
- Reject unsupported page sizes and paging modes explicitly. The initial implementation uses four-level paging and 4 KiB user pages; huge pages and LA57 require separate validated support.
- Keep physical page ownership distinct from virtual mapping ownership. A physical frame must not be returned to the allocator while any live mapping or pin still references it.

## Mapping lifetime and pinning protocol

The required ordering for a user-memory operation is:

1. Acquire a reference to the target address-space object.
2. Acquire that address space's mapping lock.
3. Validate the entire user range, including overflow, canonical bounds, page presence, user permission, and the requested read/write/execute access.
4. Pin every physical frame covered by the range. If any pin fails, release all pins already acquired and fail without exposing a partial result.
5. Retain the caller-owned array of pinned physical frames and its count.
6. Keep the mapping lock held for the entire copy. The current implementation does not have an address-space lock or a kernel-owned pin handle, so callers must provide external serialization.
7. Perform the copy through the current user virtual mapping. The current helper does not have page-fault fixups; a fault during the copy can still halt the kernel.
8. Release all pins on every success and error path.

Unmapping must follow the complementary order:

1. Acquire the address-space mapping lock.
2. Remove the leaf mapping and prevent new pins from being acquired for it.
3. Invalidate the local TLB entry. With SMP, send TLB shootdowns to every CPU that may have used the address space and wait for acknowledgements.
4. Release the mapping lock.
5. Retire the physical frame only after outstanding pins and all required TLB invalidations have completed. The current VMM API updates mapping references and local TLB state, but does not yet provide the lock or SMP shootdown protocol.

The physical allocator stores two 32-bit counters per frame: mapping references and transient pins. VMM map/unmap operations maintain mapping references. `starstruck_vmm_pin_user_range` validates the complete range, pins each backing frame, and rolls back all earlier pins if a later pin fails. Double-unpin, underflow, overflow, freeing a pinned frame, and freeing a multiply mapped frame are rejected. These counters are not SMP-safe; no atomic or lock protocol exists yet.

## Copy-in and copy-out contract

The VMM now provides `starstruck_vmm_copy_from_user` and `starstruck_vmm_copy_to_user`. They require a caller-supplied array large enough to hold one physical frame address per page. They pin the complete range before copying and unpin afterward. They currently dereference the user virtual address directly and do not recover from page faults; a caller must hold a mapping lock or otherwise prevent unmapping for the whole operation. Do not expose these helpers to ring-3 callers until fault containment and synchronization are implemented.

The production syscall copy interface must additionally:

- Accept a trusted address-space object, user virtual address, byte length, and explicit direction.
- Enforce a documented maximum transfer size and bounded page count.
- Pin the complete range before copying, or copy in bounded chunks while preserving an explicit partial-transfer contract.
- Use kernel-only mappings or a recoverable page-fault fixup path for every user-memory access.
- Return a structured error for invalid, unmapped, permission-denied, or faulting ranges.
- Release every pin and reference on all exits.
- Never expose kernel virtual addresses or physical frame numbers to user mode.

A page-table permission check alone is not a substitute for this contract.

## Synchronization and TLB rules

The current kernel does not yet provide a general SMP scheduler or address-space locking layer. Start with a single-CPU implementation whose lock semantics are explicit, then extend it for SMP before running address spaces concurrently on multiple CPUs.

For SMP, define and test a lock order covering the address-space mapping lock, physical-frame metadata lock, and TLB-shootdown coordination. Never wait for a remote CPU while holding a lock that the remote interrupt or shootdown handler must acquire. Page-table changes must become visible before TLB invalidation is requested; frame reuse must wait until invalidation completion.

Interrupt handlers must not allocate memory or block while holding an address-space lock. Teardown must be idempotent and must not free shared kernel page-table structures.

## Implementation sequence

1. Introduce a trusted address-space object and explicit create/destroy operations without launching user code.
2. Define and test kernel-shared versus process-private page-table ownership.
3. Add per-frame mapping references and pin counts to the physical-memory allocator, with overflow and rollback tests. (Implemented.)
4. Connect VMM map/unmap operations to mapping references and add bounded user-range pin/copy helpers. (Implemented; external serialization is still required.)
5. Add address-space mapping locks and test map, unmap, pin, unpin, and teardown interleavings.
6. Add fault-contained user-copy fixups and test invalid pointers, page-boundary crossings, concurrent unmap, and partial failures.
7. Add local TLB invalidation tests and, before SMP, TLB shootdown coordination.
8. Only then connect syscall buffer validation and controlled ring-3 process launch.

## Acceptance criteria

No user process may launch until the kernel can prove that kernel mappings remain supervisor-only, user mappings cannot escape their owning address space, pinned frames cannot be freed or reused, concurrent unmapping cannot invalidate an in-flight copy, TLB invalidation completes before frame reuse, and all error paths release references. The tests must exercise malicious ranges and teardown races under the emulator.
