# User Address Spaces and Memory Lifetime

## Status

The kernel currently has one global runtime VMM rooted at the CR3 value captured during kernel initialization. Its page-table pool is identity mapped, and the VMM can create supervisor and user leaf mappings. The PMM tracks per-frame mapping references and transient pins; VMM map/unmap operations update mapping references. The VMM can validate user ranges, pin all frames in a range with rollback on partial failure, and perform bounded caller-buffer copy-in/copy-out without allocating memory.

The kernel now has a single-CPU cooperative scheduler used by one foreground desktop event task. A trusted address-space object can create a private CR3 root and bounded page-table pool, share approved kernel PML4 entries, allocate owned user data pages, and tear the object down after it is no longer active. There is still no process abstraction, CR3 context switch, syscall entry path, executable user-page mapping, user-copy fault recovery, or concurrent address-space teardown. Each address space embeds its own VMM mapping lock; PMM metadata still lacks an SMP lock. The copy helpers still dereference the user virtual range directly; a page fault during the copy can halt the kernel. Do not expose them to untrusted ring-3 code yet.

## Address-space object

The initial trusted address-space object is implemented. It is a kernel-owned object, not a runnable process:

- A physical CR3 root and a kernel-accessible identity mapping for its root page. The root and private page-table pool are allocated as one contiguous PMM run.
- Ownership of the entire root/page-table-pool run. Shared kernel page-table structures are never owned or freed by the address-space object.
- A fixed user window from `0x700000000000` up to (but excluding) `0x800000000000`, occupying PML4 slots 224 through 255. This is a fixed policy boundary, not yet a virtual-range allocator.
- A bounded record of owned user pages. Each page is zeroed through a supervisor identity mapping and mapped user read/write, non-executable. Unmap and teardown refuse to remove either mapping while the frame has outstanding transient pins.
- A per-address-space VMM mapping lock and a lifetime reference count.
- No TLB generation or CPU set yet; those remain future SMP requirements.

Do not pass raw CR3 values supplied by user mode into page-table walkers. A walker must receive a trusted address-space object whose root and owned page-table pages were created or validated by the kernel.

## Kernel and user mapping policy

- The initial user window is fixed at `0x700000000000` through `0x7FFFFFFFFFFF`. Addresses outside it are rejected by the address-space API.
- PML4 slots 224 through 255 must be empty in the kernel root before an address space is created. Those slots are private to that address space.
- All other PML4 entries are copied from the kernel root and must remain equivalent and supervisor-only at the top level. The validator ignores only the hardware-maintained accessed bit; it rejects any other shared-root divergence or a user bit in a shared PML4 entry. New kernel PML4 slots must be propagated to every address space before use; the current implementation instead fails validation if the roots diverge.
- User data pages are read/write and non-executable. Executable user code mappings are not implemented yet. Never create writable-executable user mappings.
- User page-table pages remain private to their owning address space; shared kernel page tables are never freed by address-space teardown.
- Reject unsupported page sizes and paging modes explicitly. The initial implementation uses four-level paging and 4 KiB user pages; huge pages and LA57 require separate validated support.
- Keep physical page ownership distinct from virtual mapping ownership. A physical frame must not be returned to the allocator while any live mapping or pin still references it.

## Mapping lifetime and pinning protocol

The required ordering for a user-memory operation is:

1. Acquire a reference to the target address-space object.
2. Acquire that address space's mapping lock.
3. Validate the entire user range, including overflow, canonical bounds, page presence, user permission, and the requested read/write/execute access.
4. Pin every physical frame covered by the range. If any pin fails, release all pins already acquired and fail without exposing a partial result.
5. Retain the caller-owned array of pinned physical frames and its count.
6. Keep the VMM mapping lock held for the entire copy. The current copy helpers acquire this lock internally; the standalone pin API releases it before returning and does not make a later user-virtual dereference safe.
7. Perform the copy through the current user virtual mapping. The current helper does not have page-fault fixups; a fault during the copy can still halt the kernel.
8. Release all pins and the mapping lock on every success and error path.

Unmapping must follow the complementary order:

1. Acquire the address-space mapping lock.
2. Remove the leaf mapping and prevent new pins from being acquired for it.
3. Invalidate the local TLB entry. With SMP, send TLB shootdowns to every CPU that may have used the address space and wait for acknowledgements.
4. Release the mapping lock.
5. Retire the physical frame only after outstanding pins and all required TLB invalidations have completed. The address-space object now provides a per-root VMM lock and local TLB invalidation for its own map/unmap operations. It does not yet provide a unified pin-and-copy transaction or SMP shootdown coordination.

The physical allocator stores two 32-bit counters per frame: mapping references and transient pins. VMM map/unmap operations maintain mapping references. `starstruck_vmm_pin_user_range` validates the complete range, pins each backing frame, and rolls back all earlier pins if a later pin fails. Double-unpin, underflow, overflow, freeing a pinned frame, and freeing a multiply mapped frame are rejected. These counters are not yet safe for concurrent PMM operations on multiple CPUs; the VMM mapping lock does not replace a dedicated PMM metadata lock.

## Copy-in and copy-out contract

The VMM now provides `starstruck_vmm_copy_from_user` and `starstruck_vmm_copy_to_user`. They require a caller-supplied array large enough to hold one physical frame address per page. They pin the complete range before copying and unpin afterward. Each copy is limited to 64 KiB and 256 pages, uses a caller-provided page array, and holds the VMM mapping lock for the entire operation. They currently dereference the user virtual address directly and do not recover from page faults. Do not expose these helpers to ring-3 callers until fault containment and per-address-space synchronization are implemented.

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

Each address-space object embeds its own VMM mapping lock. In freestanding builds it disables local interrupts while held, preventing same-CPU interrupt reentrancy during page-table mutation or user-buffer copies. The kernel VMM retains its own lock for shared kernel mappings. PMM counters are not protected by a dedicated SMP lock, and there is no TLB shootdown coordination. Extend both before running address spaces concurrently on multiple CPUs.

For SMP, define and test a lock order covering the address-space mapping lock, physical-frame metadata lock, and TLB-shootdown coordination. Never wait for a remote CPU while holding a lock that the remote interrupt or shootdown handler must acquire. Page-table changes must become visible before TLB invalidation is requested; frame reuse must wait until invalidation completion.

Interrupt handlers must not allocate memory or block while holding an address-space lock. Teardown must be idempotent and must not free shared kernel page-table structures.

## Implementation sequence

1. ~~Introduce a trusted address-space object and explicit create/destroy operations without launching user code.~~ Implemented and host-tested; teardown refuses to destroy the active CR3.
2. ~~Define and test kernel-shared versus process-private page-table ownership.~~ Implemented with private PML4 slots 224–255 and supervisor-only shared root entries.
3. ~~Add per-frame mapping references and pin counts to the physical-memory allocator, with overflow and rollback tests.~~ Implemented.
4. Connect VMM map/unmap operations to mapping references and add bounded user-range pin/copy helpers. (Implemented; external serialization is still required.)
5. ~~Add a per-address-space VMM mapping lock.~~ Implemented. Add a dedicated PMM metadata lock and concurrency tests before SMP; current PMM operations remain single-CPU only.
6. Add fault-contained user-copy fixups and test invalid pointers, page-boundary crossings, concurrent unmap, and partial failures.
7. Add local TLB invalidation tests and, before SMP, TLB shootdown coordination.
8. Only then connect syscall buffer validation and controlled ring-3 process launch.

## Acceptance criteria

No user process may launch until the kernel can prove that kernel mappings remain supervisor-only, user mappings cannot escape their owning address space, pinned frames cannot be freed or reused, concurrent unmapping cannot invalidate an in-flight copy, TLB invalidation completes before frame reuse, and all error paths release references. The tests must exercise malicious ranges and teardown races under the emulator.
