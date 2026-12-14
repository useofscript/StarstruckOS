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
  their corresponding ABI types, and boot-services code and data to
  bootloader-reclaimable (see below). All other descriptor types are reserved,
  which keeps loader, runtime, MMIO, and unknown regions out of the general
  allocator.

## Reclaiming boot-services memory

Firmware uses `EfiBootServicesCode` and `EfiBootServicesData` only until
`ExitBootServices`. After the handoff nothing points into them, so the loader
marks them `STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE` and the kernel's
physical memory manager adds them to its free pool. On the low-end reference
machine this returns tens of megabytes to the system.

The rule is deliberately narrow:

- Only boot-services code and data (UEFI types 3 and 4) are reclaimed.
- A descriptor with the `EFI_MEMORY_RUNTIME` attribute stays reserved, because
  runtime firmware may still use it.
- A descriptor that starts below 1 MiB stays reserved. Low memory is kept for
  real-mode users such as a future SMP start-up trampoline, and keeps page 0
  out of the allocator. The kernel also clamps reclaimable ranges at 1 MiB, so
  a different loader cannot hand it low memory by mistake.
- Loader code and data (`EfiLoaderCode`/`EfiLoaderData`) stay reserved. They
  hold the kernel image, the live page tables, the kernel stack, the boot
  information, the memory map and the frame metadata, which the kernel still
  uses.
- Runtime services, ACPI NVS, ACPI reclaim and MMIO stay out of the pool.
- The kernel reserves the pages holding the ACPI RSDP and SMBIOS entry point
  when the loader reports them, in case firmware placed them in boot-services
  memory.

Frame metadata is sized for usable plus reclaimable frames. The loader sizes
it before its final `GetMemoryMap` call and adds one spare page (512 records)
for the small differences between that map and the final one.

The module is host-testable and has no dependency on GNU-EFI headers. It does
not yet call `GetMemoryMap`, allocate persistent boot-information storage,
classify loaded kernel pages, or invoke `ExitBootServices`. Those operations
must be integrated as a separate lifecycle change so the final map key can be
obtained immediately before a bounded `ExitBootServices` retry loop.
