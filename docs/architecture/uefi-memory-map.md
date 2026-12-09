# UEFI memory-map normalization

The UEFI adapter receives a firmware memory-map byte buffer, descriptor stride,
and descriptor version from `GetMemoryMap`. The portable normalizer in
`boot/uefi/memory_map.c` converts those descriptors into the fixed-width
`starstruck_memory_map_entry` records defined by `boot/include/boot_info.h`.

The normalizer:

- Requires descriptor version 1 and a descriptor stride of at least 40 bytes.
- Reads fields by their UEFI-defined byte offsets rather than relying on host
  compiler structure packing.
- Bounds descriptor count, output capacity, page counts, alignment, and
  physical-address arithmetic.
- Rejects unsorted or overlapping physical ranges.
- Coalesces adjacent ranges only when normalized type and attributes match.
- Maps conventional memory to usable, ACPI reclaim/NVS and unusable memory to
  their corresponding ABI types, and treats all other descriptor types as
  reserved. This deliberately conservative policy keeps loader, boot-services,
  runtime, MMIO, and unknown regions out of the general allocator.

The module is host-testable and has no dependency on GNU-EFI headers. It does
not yet call `GetMemoryMap`, allocate persistent boot-information storage,
classify loaded kernel pages, or invoke `ExitBootServices`. Those operations
must be integrated as a separate lifecycle change so the final map key can be
obtained immediately before a bounded `ExitBootServices` retry loop.
