# Physical Frame Metadata Bootstrap

## Status

The physical memory manager currently stores free and allocated pages as coalesced physical ranges. This is compact and suitable for early allocation, but it cannot independently track mapping references and temporary pins for every frame.

Per-frame metadata must be backed by memory reserved before the PMM becomes available. It must not depend on the kernel heap or on PMM allocations themselves; either would create a bootstrap cycle.

The initial UEFI reservation and handoff are implemented in boot-info ABI v3: the loader sizes metadata from an initial normalized map, allocates and zeroes loader-owned pages, takes a final map, and identity-maps the region read/write and non-executable. PMM bootstrap validates the capacity and reserves the region. The PMM now attaches the reserved table during bootstrap and uses compact indices across discontiguous managed ranges. It tracks mapping-reference and transient-pin counters, rejects overflow and underflow, and refuses to free a frame while either counter is nonzero. The current protocol is single-CPU only.

## Metadata representation

Use one compact metadata record for each managed 4 KiB physical frame, in the same order as the PMM's normalized managed ranges:

- A 16-bit mapping-reference count.
- A 16-bit transient pin count.

Each record is 4 bytes (boot-info v5; v3 and v4 used two 32-bit counters, 8 bytes). The table is the largest single part of the kernel's RAM, about 0.1% of installed memory, so its size matters on low-end machines: at 2 GiB the 16-bit counters save about 2 MiB. A frame can therefore have at most 65,535 live mappings and 65,535 transient pins at once. Acquire and pin refuse to go past that limit, so the caller sees a clean failure instead of a wrapped counter. If a future feature needs more mappings of one frame (for example a shared zero page counted like any other frame), it should either not count that frame or move to a wider record in a new ABI version.

The PMM's allocated/free range sets remain the source of allocation ownership. The metadata counts answer separate lifetime questions: how many live page-table mappings refer to a frame, and how many in-flight kernel operations temporarily pin it.

Zero counts mean no mapping or transient pin is held. A newly allocated frame starts with both counts zero. Mapping and pin operations must reject counter overflow. Unmap and unpin must reject underflow. A frame may be returned to the free set only when both counts are zero.

Do not conflate a mapping reference with a pin. Unmapping removes a mapping reference; a pin keeps a frame alive across an operation even after its virtual mapping is removed.

## Capacity and sizing

The metadata capacity is a count of frame records, not a guessed maximum physical address. Each record is `STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE` (4) bytes, so required storage is:

`metadata_bytes = capacity_frames * 4`

All multiplication, rounding to 4 KiB pages, and address-end calculations must be overflow-checked.

The UEFI loader should obtain an initial firmware memory-map snapshot, sum the page counts of normalized conventional/usable descriptors, and use that sum as an upper-bound capacity. It then allocates enough loader-owned pages for that many records before taking the final memory-map snapshot. The metadata allocation itself is consequently classified as reserved/loader memory and is excluded from the PMM's managed ranges. The final managed-frame count must be less than or equal to the supplied capacity.

If the final usable-frame count exceeds capacity, the kernel must reject PMM initialization. It must never truncate the table or silently omit frames. Unused metadata capacity is harmless and remains reserved until a later explicit reclamation design exists.

The loader uses a preallocated raw memory-map buffer for both snapshots. If firmware reports that this buffer is too small, boot preparation fails safely rather than attempting an allocation after the final snapshot. No allocation or free operation may occur between the final successful GetMemoryMap call and ExitBootServices, except the existing bounded retry path that refreshes the map without changing allocations.

## Boot handoff requirements

The version 3 and later boot-info ABI requires a frame-metadata physical base, allocated byte size, and frame-record capacity. Do not reinterpret reserved fields in an already published version.

Before handoff, the UEFI loader must:

1. Allocate and zero the metadata pages using firmware page allocation.
2. Include the complete metadata range in the identity-mapped kernel handoff ranges.
3. Ensure the metadata range is page-aligned, non-empty, below the supported lower-canonical mapping limit, and non-overlapping with the kernel, boot information, memory map, page-table pool, stack, framebuffer, and other live handoff artifacts.
4. Publish the physical base, exact allocated byte size, and record capacity in boot info.
5. Keep the allocation classified as reserved/loader memory in the final normalized memory map.

Before PMM bootstrap dereferences the metadata buffer, kernel validation checks the ABI version and structure size, range arithmetic, page alignment, capacity-to-byte-size relationship, non-overlap with published boot artifacts, and complete coverage by non-usable memory-map entries. It also walks the active x86-64 page tables to require identity-mapped supervisor read/write, non-executable leaves for every metadata page. The UEFI handoff-map builder independently validates identity mapping and non-overlap with the loader's other mapped handoff artifacts. PMM bootstrap then verifies that capacity covers every usable frame and reserves the region.

The metadata region is kernel-owned memory. It must be mapped supervisor read/write and non-executable. It must never be exposed to user address spaces.

## PMM API and invariants

`starstruck_pmm_init_with_metadata` accepts a caller-owned metadata buffer and capacity. Host tests supply aligned arrays; production bootstrap passes the identity-mapped UEFI region. The legacy `starstruck_pmm_init` remains available for allocator tests and contexts that intentionally do not enable lifetime tracking.

Physical-address lookup must find the containing managed range, compute the frame's compact metadata index with overflow-safe arithmetic, and reject unmanaged or unaligned addresses. The lookup must not assume that physical memory is contiguous across managed ranges.

The supervisor and user VMM map/unmap APIs acquire and release mapping references when the PMM has metadata enabled. A failed counter update leaves the leaf PTE unchanged. The current PMM/VMM path is single-CPU only.

The following operations are implemented and separately testable:

- Acquire/release a mapping reference for an allocated frame.
- Pin/unpin an allocated frame for a transient operation.
- Query mapping and pin counts for diagnostics and invariant tests.

Every operation must validate PMM state and frame ownership before changing a counter. Failed operations leave all counters unchanged. Free must reject nonzero mapping or pin counts. A multi-page pin operation belongs in a later layer and must roll back every earlier pin if any page fails.

The initial implementation is single-CPU only. Do not claim these counters are SMP-safe until the PMM metadata has a documented lock or atomic protocol. Do not add locks that can sleep or allocate from interrupt context.

## Validation requirements

Host tests must cover:

- Capacity too small, null metadata, misaligned metadata, and metadata-size overflow.
- Multiple discontiguous managed ranges and correct compact-index translation.
- First and last frame in each managed range.
- Mapping-reference increment/decrement, overflow, and underflow.
- Pin increment/decrement, overflow, and underflow.
- Rejection of freeing a mapped or pinned frame.
- Successful free after all references are released.
- Failed operations preserving all counts and allocator range invariants.

Host tests verify compact indexing across discontiguous ranges, zero initialization, capacity rejection, counter overflow/underflow, and refusal to free referenced or pinned pages. UEFI boot tests verify that the metadata region is identity mapped, excluded from PMM-managed memory, zero initialized, and large enough for the final normalized usable map.

## Deferred work

This metadata table does not itself provide address-space locking, safe user copying, TLB shootdowns, process isolation, or concurrent teardown. Those remain prerequisites before user processes can run. Metadata reclamation is also deferred; early boot metadata remains reserved for the lifetime of the kernel.
