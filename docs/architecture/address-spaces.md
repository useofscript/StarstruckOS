# User Address Spaces and Memory Lifetime

## Status

The kernel currently has one global runtime VMM rooted at the CR3 value captured during kernel initialization. Its page-table pool is identity mapped, and the VMM can create supervisor and user leaf mappings. The PMM tracks per-frame mapping references and transient pins; VMM map/unmap operations update mapping references. The VMM can validate user ranges, pin all frames in a range with rollback on partial failure, and perform bounded caller-buffer copy-in/copy-out without allocating memory.

The kernel now has a single-CPU cooperative scheduler used by one foreground desktop event task. A trusted address-space object can create a private CR3 root and bounded page-table pool, share approved kernel PML4 entries, allocate owned user data pages, and tear the object down after it is no longer active. There is still no process abstraction, CR3 context switch, syscall entry path, user-mode launch, general page-fault recovery, or concurrent address-space teardown. Each address space embeds its own VMM mapping lock; PMM metadata still lacks an SMP lock. The generic VMM copy helpers still dereference user virtual addresses directly and can halt the kernel on a fault. The address-space copy wrappers use supervisor identity mappings instead, but they are not yet wired to a syscall ABI.

## Address-space object

The initial trusted address-space object is implemented. It is a kernel-owned object, not a runnable process:

- A physical CR3 root and a kernel-accessible identity mapping for its root page. The root and private page-table pool are allocated as one contiguous PMM run.
- Ownership of the entire root/page-table-pool run. Shared kernel page-table structures are never owned or freed by the address-space object.
- A fixed user window from `0x700000000000` up to (but excluding) `0x800000000000`, occupying PML4 slots 224 through 255. This is a fixed policy boundary, not yet a virtual-range allocator.
- A bounded record of owned user pages. Each page starts user RW/NX with a supervisor RW/NX identity alias. After loading, it can be sealed read-only NX or read-only executable. For executable pages, sealing removes user write permission, then removes the supervisor writable alias, and only then clears NX on the user mapping. Unmap and teardown refuse to remove either mapping while the frame has outstanding transient pins.
- A per-address-space VMM mapping lock and a lifetime reference count.
- No TLB generation or CPU set yet; those remain future SMP requirements.

Do not pass raw CR3 values supplied by user mode into page-table walkers. A walker must receive a trusted address-space object whose root and owned page-table pages were created or validated by the kernel.

## Kernel and user mapping policy

- The initial user window is fixed at `0x700000000000` through `0x7FFFFFFFFFFF`. Addresses outside it are rejected by the address-space API.
- PML4 slots 224 through 255 must be empty in the kernel root before an address space is created. Those slots are private to that address space.
- All other PML4 entries are copied from the kernel root and must remain equivalent and supervisor-only at the top level. The validator ignores only the hardware-maintained accessed bit; it rejects any other shared-root divergence or a user bit in a shared PML4 entry. New kernel PML4 slots must be propagated to every address space before use; the current implementation instead fails validation if the roots diverge.
- New pages start RW/NX for loading. `starstruck_address_space_seal_user_page` can transition them to read-only NX or read-only executable. Executable pages retain a supervisor read-only/NX alias; the user mapping becomes RX only after the writable alias is removed. Sealing is one-way: a sealed page cannot be returned to writable state through the address-space API. If a later protection step fails, the page may remain RO/NX (or user RO/NX with a still-writable NX kernel alias if rollback also fails); it never becomes W+X. Never create writable-executable user mappings. Do not use the lower-level VMM protection calls to alter an address-space-owned page; only the address-space sealing API coordinates both aliases.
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
5. Retire the physical frame only after outstanding pins and all required TLB invalidations have completed. The address-space object provides a per-root VMM lock and local TLB invalidation. Its owned-page cleanup rejects unmap while pins remain; generic VMM unmap calls do not enforce that ownership policy. SMP shootdown coordination is not implemented.

The physical allocator stores two 16-bit counters per frame (a 4-byte record, see `physical-frame-metadata.md`): mapping references and transient pins. VMM map/unmap operations maintain mapping references. `starstruck_vmm_pin_user_range` validates the complete range, pins each backing frame, and rolls back all earlier pins if a later pin fails. Double-unpin, underflow, overflow, freeing a pinned frame, and freeing a multiply mapped frame are rejected. Pins are also held for longer periods: `starstruck_address_space_pin_user_page` pins the frame behind one mapped user page (checking the page table and the address space's mapping record agree), and user processes use it to keep their initial code and stack frames pinned while bound to a scheduler task. These counters are not yet safe for concurrent PMM operations on multiple CPUs; the VMM mapping lock does not replace a dedicated PMM metadata lock.

Each address space also keeps one record per mapped user page (up to `STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS`, 256). Since Dec 15, 2026 a record is 16 bytes instead of 32: the user window is exactly 2^32 pages, so the record stores a 32-bit page index from `STARSTRUCK_ADDRESS_SPACE_USER_BASE` instead of a full virtual address, and the user and kernel access sets are one byte each. `starstruck_address_space_mapping_virtual_address()` turns the index back into an address. This makes the whole `struct starstruck_address_space` 4,192 bytes instead of 8,288, so every process saves 4 KiB, and the kernel's six boot-smoke address spaces saved 24 KiB. The boot self-tests run one after another and each destroys its address space (which zeroes it) before the next starts, so they share two static objects in `kernel.c` instead of six (the AVX test needs two programs at once), another 16 KiB of `.bss`. Lookups still scan the same records, now half as many cache lines. There is no new limit: every page in the user window still has a record value, and the physical address is kept in full.

## Copy-in and copy-out contract

The generic VMM helpers `starstruck_vmm_copy_from_user` and `starstruck_vmm_copy_to_user` still dereference the supplied user virtual address directly. They pin pages and hold the VMM lock, but they do not recover from a page fault. Do not use these generic helpers for the new address-space objects.

The address-space API now provides `starstruck_address_space_copy_from_user` and `starstruck_address_space_copy_to_user`:

- Accept a trusted address-space object, user virtual address, byte length, and explicit copy direction.
- Enforce the fixed user window and a 64 KiB maximum transfer size, with a bounded page list.
- Pin the complete user range through that address space before copying.
- Verify each pinned frame matches an owned user-mapping record and has a supervisor NX identity mapping in the kernel root (RW for writable data, RO for sealed pages).
- Copy through those supervisor identity mappings; the user virtual address is never dereferenced by the copy loop.
- Release all pins and the temporary address-space reference on success and failure paths.
- Address-space unmap and destroy refuse to remove owned mappings while transient frame pins remain.

This removes the normal invalid-user-pointer fault path from these copies, provided the kernel identity mappings and metadata remain valid. Read-only executable user pages can be copied from; copy-out is denied by their user mapping permissions. In freestanding builds, the current CR3 must be either the kernel root or the target address-space root so those supervisor identity mappings are actually present. It is still a single-CPU contract: PMM metadata updates are not SMP-locked, and there is no general kernel page-fault recovery. The wrappers currently return a boolean rather than a structured error code. They are not yet connected to a syscall ABI.

A page-table permission check alone is not a substitute for this contract.

## Validated user-process launch descriptor

The kernel now has a trusted, kernel-owned user-process descriptor that binds a launch entry point and initial stack to one validated address-space object:

- The entry byte must be present, user-accessible, readable, and executable in that address space.
- The byte immediately below the initial stack top must be present, user-accessible, readable, and writable.
- The stack top must be 16-byte aligned and remain inside the address-space user window.
- The descriptor retains the address-space object before publishing its initialized state and releases that reference only during explicit destruction.
- Its IRETQ frame is built with the existing sanitized selector and RFLAGS policy. Validation rechecks the mappings and frame before a future launch operation.

This is launch metadata only. It does not create a scheduler task, change CPL, execute IRETQ, or expose a syscall. Mapping checks can become stale after validation; the eventual launch path must serialize mapping changes with process activation and must establish fault containment before enabling user execution. A failed mapping revalidation prevents launch. Do not treat a prepared descriptor as proof that ring-3 execution is ready.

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
6. ~~Add a kernel-owned user-process launch descriptor that validates executable entry and writable stack mappings and retains its address space.~~ Implemented as preparation metadata only; it does not launch ring-3 code. Add fault-contained user-copy fixups and test invalid pointers, page-boundary crossings, concurrent unmap, and partial failures.
7. Add local TLB invalidation tests and, before SMP, TLB shootdown coordination.
8. Only then connect syscall buffer validation and controlled ring-3 process launch.

## Acceptance criteria

No user process may launch until the kernel can prove that kernel mappings remain supervisor-only, user mappings cannot escape their owning address space, pinned frames cannot be freed or reused, concurrent unmapping cannot invalidate an in-flight copy, TLB invalidation completes before frame reuse, and all error paths release references. The tests must exercise malicious ranges and teardown races under the emulator.


## User-fault diagnostic snapshots

The exception path captures an allocation-free snapshot for CPL3 exceptions: the scheduler task ID currently known to the kernel, vector, hardware error code, user RIP/RFLAGS/RSP/SS, and CR2 for page faults. CR2 is recorded only for vector 14; other exception records require a zero fault address. The helper rejects kernel-origin frames and vectors outside the architectural exception range.

This is diagnostic state only. It does not resume the user context, mark a task ZOMBIE, release an address space, or make ring-3 execution safe. The live dispatcher still halts after recording a user fault. A future containment path must prove that the interrupted task is a registered user process, switch away from its exception stack, and perform termination and reaping from a different kernel stack.
