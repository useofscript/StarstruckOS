# StarstruckOS Bootloader Architecture

## 1. Purpose

The StarstruckOS bootloader is a first-party, modular program responsible for taking a machine from its firmware-defined startup environment to a validated kernel entry point. It must be understandable, diagnosable, configurable, and conservative around persistent firmware and disk state.

"Universal" is a direction, not a compatibility guarantee. Firmware interfaces, CPU architectures, executable formats, storage controllers, and security policies differ. StarstruckOS will support these through explicit platform adapters and a stable handoff contract rather than pretending one binary can erase those differences.

## 2. Support strategy

### Initial supported target

- x86-64 PCs.
- UEFI firmware as the primary modern boot path.
- GPT partitioning with a FAT32 EFI System Partition.
- A native x86-64 ELF64 kernel image.
- QEMU with OVMF as the first automated UEFI test environment.

### Compatibility path

- Retain the existing legacy BIOS loader as an experimental compatibility target.
- Do not treat the current 16-bit/32-bit BIOS chain as the architecture for the modern kernel.
- Add BIOS support to the shared boot protocol only after the UEFI path and kernel handoff are stable.
- ARM64 and additional firmware environments require separate adapters, toolchains, and hardware/emulator test matrices. They are not implied by x86-64 support.

## 3. Layered architecture

1. **Firmware adapters**: UEFI application entry and, separately, a legacy BIOS entry chain. Each adapter handles firmware-specific discovery, storage access, graphics, and memory-map acquisition.
2. **Boot core**: configuration parsing, boot menu state, image validation, ELF loading, recovery policy, diagnostics, and construction of the common boot information structure.
3. **Platform services**: narrow interfaces for block/file access, console output, framebuffer, timers, and memory allocation. Firmware-specific calls remain behind the adapter boundary.
4. **Kernel handoff**: a versioned, architecture-specific ABI describing the loaded kernel and discovered platform state, including optional recovery metadata.
5. **Kernel entry**: validates the handoff structure before using any supplied address or device information.

The core must not depend on a specific firmware API. Firmware adapters must not invent private kernel handoff formats.

## 4. Kernel image and loading rules

The initial kernel format is ELF64 for x86-64.

The loader must:
- Validate ELF magic, class, endianness, machine type, version, header sizes, program-header bounds, and supported segment types.
- Reject integer overflow, out-of-file ranges, invalid alignment, overlapping destination ranges, unsupported relocations, and addresses outside the allowed physical-memory policy.
- Load only explicitly supported PT_LOAD segments; zero-fill the p_memsz - p_filesz tail.
- Validate the entry point lies inside an executable loaded segment.
- Enforce resource limits for kernel size, segment count, command line, and initrd.
- Never execute an image merely because its filename or extension looks correct.

The first implementation should use a documented fixed physical load policy. Relocation and higher-half kernel loading can be introduced later with dedicated tests.

## 5. Common boot information ABI

boot/include/boot_info.h defines the versioned handoff contract. Version 2 retains the fixed-width v1 fields and appends a physical pointer and size for an optional, separately versioned recovery information record.

The base contract carries:
- ABI version and structure size.
- Firmware boot mode and feature flags.
- Kernel physical base, loaded size, and entry address.
- A normalized memory map with explicit entry size and count.
- Framebuffer address, dimensions, pitch, and pixel format when available.
- ACPI RSDP and SMBIOS entry-point physical addresses when discovered.
- Optional initrd and command-line ranges.
- Bootloader identity and version.
- Optional recovery metadata pointer and exact byte size.

The recovery record carries its own version and size, boot reason, failed-attempt count, flags, optional crash-record range, and known-good image range. The bootloader and kernel validate every range, version, size, and count before use. All addresses are physical addresses. Memory-map entries are normalized by the bootloader and are not raw EFI descriptors.

The ABI is append-only where possible. Incompatible changes require a new version. The kernel checks version and structure size before reading optional fields. The kernel must not assume firmware services remain callable after handoff.

## 6. UEFI lifecycle

The UEFI adapter should follow the UEFI application lifecycle:

1. Capture the image handle and system table at entry.
2. Discover the boot volume through UEFI protocols; do not assume a fixed disk number or partition index.
3. Read a bounded configuration file and show a usable default menu.
4. Load and validate the selected kernel and optional initrd.
5. Collect graphics, ACPI, SMBIOS, and memory information.
6. Prepare the final memory map and boot information structure.
7. Obtain the final memory map and call ExitBootServices using its current map key. If the map changes and the call fails, reacquire the map and retry within a bounded policy.
8. Transfer control to the kernel using the documented x86-64 calling convention and handoff ABI.

After successful ExitBootServices, the loader must not call Boot Services. Runtime Services availability is platform-dependent and must be described separately; the kernel must not rely on them for basic operation.

## 7. Boot selection and recovery policy

The boot menu should provide normal boot, a verified known-good entry, and Fyxa Sentinel recovery when available. It should default to normal boot after a configurable timeout, unless validated boot-state metadata indicates repeated failures or a crash requiring recovery.

A boot attempt is not successful merely because control was transferred to the kernel. A later kernel health checkpoint must commit a success record. Attempt tracking uses a versioned, checksummed, dual-slot metadata record on a protected boot/recovery area; firmware NVRAM is not the sole source of truth.\n\nThe initial portable record validator and A/B selector live in `boot/state/boot_state.c`, with the fixed-layout contract in `boot/state/boot_state.h`. This code validates record structure, status/reason values, reserved fields, and CRC-32, then selects the newer valid sequence with wrap-safe comparison. It does not yet read or write a storage device, guarantee atomic persistence, or implement boot-attempt tracking in the bootloader. Those guarantees belong to the future storage backend and must be tested against its actual write semantics.

The bootloader must tolerate corrupt or missing metadata conservatively, bound automatic recovery attempts, and avoid recovery reboot loops. It must never silently rewrite partition tables, NVRAM boot order, Secure Boot keys, or user data. See [Fyxa Sentinel recovery architecture](fyxa-sentinel.md).

## 8. User experience requirements

The default boot experience should be quiet and predictable.

- Automatically boot the default entry after a configurable timeout.
- Provide keyboard navigation, a visible countdown, and a clear selected-entry state.
- Offer normal boot, known-good boot, Sentinel recovery, and firmware setup/reboot options only when supported.
- Remember the last known-good entry only after the kernel reports a successful boot through the defined health checkpoint.
- Keep advanced options available without exposing them as mandatory steps.
- Provide serial diagnostics and a readable on-screen error summary.
- Use stable error codes with a short human-readable explanation and a suggested safe next action.
- Configuration errors must fall back to safe defaults where possible rather than leaving the machine at an unexplained blank screen.

The first implementation may use a text menu. A graphical menu is optional and must not become a boot dependency.

## 9. Configuration

Use a small, documented, versioned text configuration format. Version 1 is line-oriented UTF-8/ASCII-compatible text with `key=value` records and comments beginning with `#`. The parser reads at most 4096 bytes, accepts CRLF or LF line endings, and rejects unknown keys, duplicate fields, malformed values, and missing required fields.

Global keys must appear before the first entry:

- `version=1` is required.
- `default=<name>` is required and must match a declared entry.
- `timeout=0..30` is optional; the default is three seconds and zero waits for input.

Each `entry=<name>` starts a new named entry. Up to four entries are accepted. Entry names contain lowercase letters, digits, underscores, or hyphens. Entry fields are:

- `title=<printable text>` (optional; defaults to the entry name).
- `kernel=\EFI\STARSTRUCK\kernel.elf` (required).
- `initrd=\EFI\STARSTRUCK\initrd.img` (optional).
- `cmdline=<printable ASCII command line>` (optional).

Kernel and initrd paths must be absolute UEFI-style paths, use backslashes, and contain no empty, `.`, or `..` path components. Values are length-bounded; control characters, duplicate fields, duplicate entry names, invalid paths, and unknown keys are rejected. A malformed configuration causes the UEFI application to retain safe defaults rather than partially applying settings.

The menu lists every entry from the configuration, in file order and by its `title`, followed by Restart and Shut down. The chosen entry's kernel goes through the same signature check and ELF64 loader as the default entry.

Themes and visual customization belong in a later presentation layer. They must not complicate the trusted image-loading path.

## 10. Security model

- Treat configuration, kernel images, initrds, filesystem metadata, recovery records, and firmware tables as untrusted input.
- Bounds-check every read and arithmetic operation.
- Keep parsing code small and fuzzable.
- Do not disable Secure Boot or modify trust databases automatically.
- Secure Boot support must verify signatures according to a documented trust policy; a successful file read is not authentication.
- Keep cryptographic verification and key-management policy separate from UI code.
- Do not expose arbitrary memory writes, shell execution, or unrestricted firmware-variable editing through the boot menu.
- Provide a recovery path that does not require network access.
- Recovery images, runtime packages, and model weights must be authenticated before activation.
- Recovery volumes should be mounted read-only until a repair transaction is explicitly authorized.

## 11. Diagnostics and error handling

Errors should identify the phase and stable code, for example:

- BOOT-E001: no supported boot volume found.
- BOOT-E010: configuration invalid; defaults used.
- BOOT-E020: kernel file not found.
- BOOT-E021: kernel image malformed or unsupported.
- BOOT-E022: kernel segment violates loading policy.
- BOOT-E030: memory map unavailable.
- BOOT-E031: unable to exit firmware boot services.
- BOOT-E040: no usable display; serial diagnostics remain available.
- BOOT-E050: recovery image unavailable or failed validation.
- BOOT-E051: boot-state record invalid; conservative defaults used.

Diagnostics must avoid dumping secrets or arbitrary memory contents. Debug output can be more verbose, but the normal screen should explain what happened and what the user can safely try.

## 12. Performance requirements

- Avoid unnecessary device scans; use firmware-provided handles and protocols first.
- Read files in bounded, efficient operations.
- Avoid repeated parsing and redundant copies of large images.
- Keep the normal menu path responsive and low overhead.
- Do not load Fyxa models or initialize GPU compute on the normal boot path.
- Measure firmware-to-kernel time separately from kernel initialization and recovery startup.
- Do not trade validation, memory safety, or recovery behavior for small boot-time gains.

## 13. Verification plan

The bootloader is not considered reliable based on a successful build alone.

Automated tests should cover:
- ELF header and program-header validation, including malformed and overflow cases.
- Configuration parser bounds, invalid syntax, defaults, and timeout behavior.
- Memory-map normalization and ABI version/size checks.
- Recovery-record version, size, pointer, and range validation. The current crash-record unit test covers structure validation, bounded fields, flags, and CRC-32; the recovery-range test covers reserved-region containment and overflow rejection. Panic-path capture and actual physical-memory mapping remain future integration tests.
- Boot-attempt record corruption, interrupted writes, sequence ordering, and health confirmation. The current unit test covers record validation, CRC-32, slot selection, and sequence edge cases; storage interruption and health-confirmation integration remain future tests.
- Kernel segment loading and zero-fill behavior.
- UEFI boot under OVMF in QEMU, including missing and malformed kernel and recovery images.
- Recovery selection after simulated failed boots and bounded recovery-loop behavior.
- Sentinel CPU fallback when GPU initialization fails.
- Repair preconditions, transaction interruption, postcondition failure, and rollback.
- Legacy BIOS boot under SeaBIOS in QEMU when the compatibility adapter is maintained.
- Secure Boot enabled/disabled behavior once signature verification is implemented.

Every test report must distinguish compilation, unit tests, emulator boot, and real-hardware validation. Passing one does not imply the others.

## 14. Implementation milestones

1. **Contract and design**: versioned boot ABI, architecture, error model, recovery design, and test plan.
2. **UEFI hello/diagnostic application**: build a native x86-64 EFI executable, discover the boot volume, and display a stable diagnostic screen under OVMF.
3. **Kernel loading**: bounded ELF64 parser/loader, initrd support, and handoff structure population.
4. **ExitBootServices and kernel entry**: robust memory-map retry, transition to kernel, and serial confirmation.
5. **Boot menu and configuration**: default, known-good, and recovery entries; timeout; keyboard navigation; clear error handling.
6. **Sentinel recovery image**: independent minimal recovery kernel/runtime and deterministic diagnostics.
7. **Boot-state and crash handoff**: health confirmation, bounded panic record, watchdog/reset, and recovery selection.
8. **Repair and rollback**: typed repair executor, transaction journal, Vault integration, and verification.
9. **Fyxa profiles**: CPU baseline followed by optional GPU acceleration.
10. **BIOS compatibility adapter and security polish**: preserve legacy support without coupling it to UEFI; implement signed-image policy and broader hardware testing.

No milestone should be described as universal or production-ready until its supported hardware and test matrix are published.


## 15. Current UEFI boot-menu implementation status

Updated Dec 21, 2026, after the first new-user test found the menu hard to read and the Recovery entry missing.

- **Items.** One item per configuration entry, shown by its `title` (shipped: "Start StarstruckOS" and "Recovery"), then Restart and Shut down. Without a valid configuration there is one start item, "Start StarstruckOS", which keeps the safe diagnostic default. Before this change the menu was a fixed list (load default kernel, restart, power off) and never showed the configured entries, which is why Recovery was missing. Item building is in `boot/uefi/boot_menu.c`.
- **Look.** When the firmware has a graphics screen, the menu is drawn through the firmware's Blt call with the desktop's 20 px Arimo heading font (`kernel/x86_64/font_atlas.h`), enlarged 1x to 3x by screen height (2x on 1280x800 and 1920x1080): a dark background, the selected item on a blue bar, a short hint line and the countdown below. Only the lines that change are redrawn. Without graphics it falls back to the text console with the same items. The font adds about 16 KB to the loader image and no RAM to the running kernel.
- **Keys.** Up and Down move the selection and stop the countdown, so the user has time to read; Enter confirms; Escape picks the default entry.
- **Timeout.** Three seconds by default; `timeout=` 0 through 30, where 0 waits for a key.
- **A start that fails.** If an entry the user picked by hand cannot start before the firmware handoff (for example `recovery.elf` is not built yet), the menu comes back with a plain message ("Recovery is not installed on this computer yet.") and no countdown. Automatic starts (countdown or Escape) keep the old fallback to diagnostics. The signature policy and its refusals are unchanged.
- **Tests.** `make test-uefi-boot-menu` (host) checks the item list, sizes and that drawing never writes outside its strip. `make test-uefi` checks the graphics marker and that both entries are listed, and its keyboard runs pick Shut down from a menu without a configuration and pick Recovery, come back to the menu, then Shut down.

Recovery itself (Fyxa Sentinel, see `fyxa-sentinel.md`) is not built yet; the entry is listed so it is ready when it is.

## 16. Current ELF64 loader-core implementation status

The experimental UEFI build now includes a host-testable ELF64 validation and physical-segment loading module in `boot/uefi/elf64.c`.

- Accepts only little-endian ELF64 x86-64 `ET_EXEC` images with supported header versions and bounded program-header tables.
- Validates `PT_LOAD` file and memory ranges, physical/virtual identity addresses, page alignment, power-of-two segment alignment, executable entry-point containment, and non-overlapping page ranges.
- Rejects writable-executable segments, unsupported program-header types, out-of-file reads, integer overflow, physical addresses outside the initial 1 MiB-to-4 GiB policy, and aggregate segment memory above 64 MiB.
- Loads validated segments through a narrow allocate/release callback interface, copies file-backed bytes, and zero-fills the `p_memsz - p_filesz` tail. A failed allocation releases previously allocated segments.
- Host unit tests cover valid images, malformed class/machine, program-header bounds, invalid segment sizes and addresses, W+X rejection, entry-point validation, and segment copy/zero-fill behavior.

The UEFI application now opens the configured default kernel path, reads the image into a bounded buffer, validates it, allocates the requested physical pages through UEFI Boot Services, copies each segment, and zero-fills each memory tail. The staged pages are deliberately released after validation because the kernel handoff is not implemented. OVMF CI builds a synthetic x86-64 ELF image, places it on the EFI System Partition, and verifies that the UEFI application successfully stages it.

This is still not a complete firmware boot path. The application does not load initrds, establish final page tables, collect the final memory map, call `ExitBootServices`, or transfer control to the kernel. The current loader requires identity-mapped virtual/physical addresses and a fixed physical load policy; it does not perform relocations or support higher-half kernels. A successful staging test must not be described as a successful kernel boot.


## 17. Current UEFI memory-map capture status

The UEFI application now performs a bounded firmware memory-map snapshot after staging the configured ELF64 kernel:

- Calls `GetMemoryMap` first to obtain the required buffer size and descriptor stride.
- Allocates a loader-data buffer with bounded descriptor slack, then retries at most three times if the map grows before the read completes.
- Passes the returned descriptor size and version to the portable normalizer; it does not assume the firmware descriptor structure's compiler packing.
- Rejects unsupported descriptor versions, malformed ranges, unsorted/overlapping ranges, and normalized output beyond the fixed 256-entry limit.
- Reports the normalized range count in the UEFI console and verifies successful capture under OVMF in CI.

This is a diagnostic snapshot only. The raw buffer and normalized entries are released or remain temporary, and no final boot-information structure is published. The application does not yet preserve loaded kernel pages through the firmware transition, prepare page tables, or call `ExitBootServices`. The returned map key is intentionally not used after any allocation or free operation. A later handoff change must allocate all persistent structures first, obtain a fresh map key immediately before `ExitBootServices`, and retry only by reacquiring the map without performing unrelated allocations between retrieval and the exit call.

## 18. Current UEFI boot-information builder status

A host-testable builder now initializes the version-2 `starstruck_boot_info` record for an x86-64 UEFI boot:

- Sets the ABI version and exact structure size.
- Sets UEFI boot mode and the UEFI feature flag.
- Records the kernel physical span and entry point after checking alignment, arithmetic overflow, and entry-point containment.
- Records the physical address, fixed entry size, and bounded count of a caller-owned normalized memory map.
- Zeroes all optional fields so unavailable framebuffer, ACPI, SMBIOS, initrd, command-line, and recovery metadata cannot contain stale data.

The builder is deliberately allocation-free and does not claim ownership of the memory-map storage. The caller must provide page-aligned, persistent storage and ensure the map is valid before publishing the record. Host tests cover initialization, zeroed optional fields, invalid pointers/counts, alignment, overflow, and entry-point bounds.

This helper is not yet called by the UEFI application. The kernel image is still released after staging, and no boot-information record is passed to a kernel. The next integration step must preserve all referenced storage, populate real platform metadata, construct final page tables, and only then attempt the bounded firmware-services exit sequence.


## 19. Current persistent UEFI boot-information preparation status

The UEFI application now allocates page-backed storage for the raw firmware map, normalized StarstruckOS map, and version-2 boot-information record before taking its diagnostic memory-map snapshot.

- The raw descriptor buffer is bounded to 16 pages; normalized-map storage is sized for the fixed 256-entry limit; the boot-information record occupies a dedicated page.
- All three allocations are made before GetMemoryMap. The application performs no firmware allocation or free between that call and normalization/building, so the captured map is not invalidated by its own preparation steps.
- The normalized map is written directly into its page-backed storage. The boot-information builder records its physical address, entry size, and count.
- Kernel segment pages remain allocated while the boot-information record is constructed. The record describes the physical span covering the loaded segments and uses the validated ELF entry point.
- If allocation, map capture, normalization, or ABI construction fails, the application releases any partially allocated metadata and falls back to diagnostics.

This remains a preparation/validation milestone, not a kernel handoff. The diagnostic path releases the metadata and kernel allocations before returning to firmware. The map key is not used, ExitBootServices is not called, final page tables and a kernel stack are not prepared, and control is not transferred. The raw-map buffer has a fixed capacity; firmware maps that exceed it fail safely rather than triggering an allocation after the map snapshot. A later handoff milestone must retain all referenced pages, prepare the final execution environment, obtain a fresh map key, and implement a bounded ExitBootServices retry without intervening allocations.


## 20. Current x86-64 kernel stack preparation status

The UEFI loader now reserves a dedicated stack allocation before capturing its diagnostic firmware memory-map snapshot.

- The allocation contains one leading page reserved as a future guard page and 16 usable pages (64 KiB).
- The stack-layout helper validates page alignment, minimum/maximum stack size, arithmetic overflow, and the lower canonical-address boundary used by the current identity-mapped x86-64 design.
- The usable stack pages are zeroed before use. The computed stack top is 16-byte aligned.
- The allocation remains reserved while the normalized memory map and boot-information record are built, so the snapshot accounts for the stack allocation.
- Host tests cover valid layout, guard-page offset, alignment, size limits, overflow, and canonical-address boundary conditions. OVMF CI verifies that the UEFI application reserves the stack.

The guard page is only reserved, not yet unmapped: no final page tables are installed, and the computed stack top is not yet loaded into RSP. The diagnostic path releases the allocation before returning to firmware. The kernel is not entered and ExitBootServices is not called. The next milestone must construct and validate page tables that deliberately omit the guard page, map every required handoff range, and switch to this stack only in a dedicated non-returning transition stub after the final firmware-services exit.


## 21. Current x86-64 page-table builder status

A portable, host-testable four-level x86-64 page-table builder now exists in `boot/uefi/x64_paging.c`.

- Builds identity mappings with 4 KiB page leaves using a caller-provided, page-aligned, physically contiguous page-table pool.
- Maps the page-table pool itself as readable, writable, and non-executable so the tables remain accessible after activation.
- Accepts bounded, explicit mapping ranges and validates page alignment, nonzero size, arithmetic overflow, lower-half canonical-address bounds, and mapping permissions.
- Requires readable mappings, rejects writable+executable mappings, and sets the NX bit on non-executable leaves. The eventual transition code must enable EFER.NXE before activating these tables.
- Rejects overlapping input ranges and input ranges that overlap the page-table pool. The caller must describe all required kernel, boot-information, memory-map, loader-transition, and stack ranges explicitly.
- Does not map omitted ranges. In particular, the caller must omit the reserved stack guard page.
- Bounds construction to a fixed page-table pool and a maximum mapped-page budget; it performs no allocation and cannot silently grow the pool.

Host tests cover identity mapping, executable/read-only and writable/NX leaf permissions, a deliberately unmapped guard-page hole, invalid alignment and flags, canonical-address overflow, overlapping ranges, page-table-pool overlap, and pool exhaustion. The Makefile and UEFI CI workflow run these tests.

This is a builder foundation only. The UEFI application does not yet allocate or populate this page-table pool, enumerate all handoff ranges, map the EFI image and transition stub, activate CR3, enable NXE, switch stacks, or call `ExitBootServices`. The helper has not been integrated into a live firmware transition. The next integration step must derive ranges from validated loaded segments and persistent boot artifacts, include the loader's transition code and required data, verify the guard page is absent, and test the resulting mappings under OVMF without transferring control to the kernel.


## 22. Current x86-64 handoff mapping-plan status

A portable mapping-plan helper now derives explicit identity-map ranges from the validated ELF load plan, loaded segment records, persistent boot artifacts, reserved kernel stack, page-table pool, and caller-supplied loader code/data ranges.

- Kernel segment permissions are translated from ELF flags into read, write, and execute permissions. Writable+executable segments are rejected.
- The boot-information record and normalized memory map are mapped read-only.
- The page-table pool and usable kernel stack are mapped read/write and non-executable.
- Loader transition code is mapped read/execute; loader transition data is mapped read/write and non-executable.
- The stack mapping begins at the usable-stack base, not the allocation base. The reserved leading guard page is therefore intentionally absent.
- All ranges are checked for page alignment, nonzero size, overflow, lower-half canonical bounds, and overlap. The helper checks that the loaded segment list matches the validated ELF plan.

The helper requires the caller to supply accurate loader-code and loader-data physical ranges. It does not guess EFI image section boundaries or assume the entire EFI application has uniform permissions. Host tests cover permission translation, segment/plan mismatches, W+X rejection, invalid regions, overlap, capacity, and the omitted guard page. The test is included in the Makefile and UEFI CI.

This remains a mapping-plan milestone, not an activated address space. The UEFI application does not yet call this helper, derive real EFI image/transition ranges, allocate the page-table pool, activate CR3, enable EFER.NXE, switch stacks, or call `ExitBootServices`. The next integration must obtain trustworthy EFI image section boundaries and transition-stub ranges, retain all referenced allocations, build the tables, and verify the exact mappings under OVMF while leaving the current firmware address space active.


## 23. Inspect the loaded UEFI image's PE sections

The UEFI adapter now inspects the already-loaded EFI application's in-memory PE32+ image using the firmware-provided `EFI_LOADED_IMAGE_PROTOCOL` image base and image size. The bounded parser validates the DOS and PE signatures, AMD64 machine type, PE32+ optional-header format, section count, section-table bounds, section alignment, image bounds, and physical-address arithmetic.

Each non-empty section is converted into a 4 KiB identity-map candidate. The parser translates PE read/write/execute characteristics into the x86-64 mapping flags, sorts the ranges, and merges sections that occupy the same hardware page. Because x86-64 page permissions apply to whole pages, merged permissions are the union of every section sharing that page. A page that would become writable and executable is rejected rather than silently weakening W^X.

The current UEFI application reports the validated section-range count for diagnostics. The ranges are not yet passed into the handoff-map builder. That integration must preserve multiple discontiguous code/data ranges, account for image headers and any transition stub, and validate that every address remains allocated and identity mapped. This parser does not authenticate the EFI executable, change firmware page permissions, activate CR3, enable EFER.NXE, call `ExitBootServices`, or transfer control. OVMF validates the inspection path; real-firmware behavior remains unverified.


## 24. Integrate PE section permissions into the handoff mapping planner

The handoff mapping-plan API now accepts the bounded PE parser's complete list of loaded EFI image section ranges instead of a guessed single loader-code range and loader-data range.

- Each discontiguous section range retains its actual page-level read/write/execute flags.
- The planner validates every loader range for alignment, nonzero size, overflow, lower-half canonical bounds, required read permission, supported flags, and W^X.
- Loader sections are included in the same overlap validation as kernel segments, boot metadata, the page-table pool, and usable kernel stack.
- Capacity is bounded by the ELF segment limit, PE section limit, and fixed metadata/stack ranges.
- Host tests verify distinct RX and RW/NX loader sections, overlap rejection, W+X rejection, and the existing omitted stack guard page.

This connects the two portable planning components, but the UEFI application does not yet invoke the combined planner or activate the generated page tables. The EFI image header and any code/data outside the parsed sections still require explicit treatment before a real transition. The dedicated transition stub, loader-stack strategy, page-table-pool allocation, final memory-map capture, ExitBootServices retry, CR3 activation, EFER.NXE enablement, and kernel entry remain unimplemented.


**Page-table pool ownership clarification:** the mapping planner validates the pool and rejects overlap with every requested range, but does not emit the pool as an ordinary range. The page-table builder itself maps every page in its backing pool as writable/NX. This avoids duplicate mappings and matches the builder's contract.


## 25. Construct the UEFI handoff page tables without activating them

The UEFI application now reserves a bounded 128-page page-table pool before taking its diagnostic firmware memory-map snapshot. After the snapshot and boot-information record are prepared, it passes the validated ELF plan, loaded segment records, persistent metadata ranges, parsed PE section ranges, page-table pool, and validated kernel-stack layout into the handoff mapping planner.

The mapping planner verifies the complete range set and rejects overlap with the table pool. The page-table builder then constructs four-level identity mappings in the reserved pool. The builder maps its own pool as writable/NX, maps the usable kernel stack while omitting its reserved guard page, and preserves the requested kernel and loader permissions. The UEFI application records the root physical address and pages-used count for diagnostics.

The page-table pool is allocated before GetMemoryMap and retained through construction. No allocation or free is performed between the memory-map capture and table construction. The diagnostic path releases the pool and all other temporary boot allocations after validation.

**Safety boundary:** the generated root is not loaded into CR3. EFER.NXE is not enabled, RSP is not switched, ExitBootServices is not called, and the kernel is not entered. The current firmware address space remains active. The builder's unit tests are now wired to a real Makefile target and the UEFI application links both the paging builder and mapping planner. This milestone validates construction only; a dedicated transition stub and complete post-firmware-exit execution contract are still required.


## 26. Add a non-returning x86-64 transition primitive

A standalone assembly transition primitive now defines the final CPU-state handoff contract. It accepts the page-table root, kernel stack top, kernel entry point, and boot-information pointer using the UEFI application's System V AMD64 C ABI.

When called, the primitive:
- Disables maskable interrupts and clears the direction flag.
- Switches immediately to the reserved kernel stack.
- Enables EFER.NXE and supervisor write protection.
- Ensures CR4.PAE is set.
- Loads a private flat GDT and reloads the code/data segment selectors.
- Loads the supplied CR3 root and jumps to the kernel entry point.
- Passes the boot-information pointer in RDI and never returns.

The GDT descriptor is constructed on the new stack; the GDT itself resides in the EFI image data section, which is included by the PE section mapping plan. The transition code resides in the EFI image executable section and is therefore included in the mapped PE ranges.

A static disassembly test verifies the required control-register, MSR, GDT, interrupt, far-return, and jump instructions. The primitive is linked into the UEFI application. Its controlled invocation after firmware exit is implemented in section 27.

Before this primitive can be used, the loader must validate NX support, acquire a final memory map, successfully complete ExitBootServices, retain every referenced page, and prove the transition code, GDT, stack, page-table pool, boot-info structure, and kernel entry are all mapped. The kernel-entry contract is: RDI points to versioned boot information, RSP is 16-byte aligned, interrupts are disabled, and the kernel must establish its own IDT, interrupt state, FS/GS bases, and runtime environment. No kernel entry or real-hardware handoff is claimed by this milestone.


## 27. Exit UEFI services and enter the synthetic x86-64 kernel

The UEFI loader now performs a real, bounded firmware exit and invokes the transition primitive after the complete handoff mapping and page-table construction checks succeed.

Before the final exit sequence, the loader checks CPUID extended feature bit NX, prints all diagnostics, closes the boot-volume file handle, and retains the loaded kernel segments, boot-information page, normalized memory-map buffer, guarded kernel stack, and page-table pool. No allocation or free occurs after the final map capture begins.

The finalization routine performs the following sequence:
1. Calls GetMemoryMap into the preallocated raw-map buffer.
2. Normalizes the firmware descriptors into the preallocated kernel memory-map buffer.
3. Rebuilds the version-2 boot-information record with the final map count.
4. Calls ExitBootServices with the exact map key returned by that GetMemoryMap call.
5. Retries with a fresh map only when ExitBootServices returns EFI_INVALID_PARAMETER, with at most three attempts. It performs no allocation, free, console output, protocol operation, or unrelated firmware call between each map capture and exit attempt.

If final-map preparation fails before the first exit attempt, the loader releases its temporary allocations and returns to diagnostics. If an exit attempt fails in a way that may have partially shut down firmware services, the loader halts rather than attempting unsafe cleanup or returning to firmware. After a successful ExitBootServices call, the only next operation is the non-returning x86-64 transition primitive.

The transition primitive switches to the dedicated kernel stack, enables NXE and supervisor write protection, loads the private GDT and segment selectors, activates the constructed CR3 root, and jumps to the ELF entry point. It passes the boot-information address in RDI. The kernel stack's leading guard page remains unmapped.

The OVMF test kernel now validates that RDI is non-null and points to boot-information version 2 with the expected 184-byte structure size. It writes the marker STARSTRUCK KERNEL: handoff reached to the debug port and halts. The QEMU/OVMF smoke test requires this marker, so it now proves that the loader exited firmware services, switched address spaces and stacks, and reached the kernel entry rather than merely staging the ELF image.

**Scope and limitations:** this is a minimal synthetic kernel-entry proof under OVMF, not a complete operating system boot. The kernel still needs an IDT and exception handlers, interrupt-controller setup, physical memory management, page allocator, framebuffer/console, device drivers, and a defined runtime ABI. The kernel must establish its own IDT and FS/GS bases immediately. No real-hardware firmware compatibility claim is made yet.


## 28. Replace the handoff fixture with a minimal x86-64 kernel runtime

The UEFI smoke-test image is now a small freestanding x86-64 kernel rather than a single assembly halt loop. Its entry stub calls a C kernel main using the documented System V AMD64 entry contract: RDI contains the version-2 boot-information pointer and RSP is 16-byte aligned.

The kernel uses a dedicated linker script that places the ELF header, executable text, read-only data, and writable IDT data in separate 4 KiB-aligned PT_LOAD ranges. This satisfies the loader's strict page-aligned segment and W^X requirements. The early IDT is file-backed in the writable segment so it does not depend on an unaligned standalone BSS load segment.

The kernel performs early runtime validation before announcing itself:
- Installs a 256-entry IDT using the transition GDT's kernel code selector. All entries currently route to one fatal handler that writes a debug-port message and halts; vector-specific exception frames and recovery are not implemented.
- Validates the boot-information version, structure size, UEFI mode/flag, kernel physical span, and kernel entry bounds.
- Validates the normalized memory-map pointer, entry size/count, canonical address bounds, page alignment, nonzero page counts, arithmetic overflow, entry types, sorted non-overlapping ranges, and usable-page accumulation.
- Reports the validated usable-memory total and emits STARSTRUCKOS: kernel online.
- Leaves maskable interrupts disabled and halts safely after initialization.

The OVMF smoke test now requires both the boot-information validation marker and the kernel-online marker. This verifies that the transition reaches compiled C code, that the new stack supports a normal function call, that the kernel can load its own IDT, and that it can safely read and validate the handoff memory map.

**Still not implemented:** exception-specific diagnostics and recovery, a TSS/double-fault IST stack, interrupt-controller setup, enabling interrupts, physical/virtual memory allocators, scheduler, framebuffer/console, storage/network drivers, and the rest of the OS runtime. This is an early kernel foundation, not yet a usable desktop or general-purpose operating system.


## 29. Add vector-specific early exception diagnostics

The early IDT now points CPU exception vectors 0–31 at dedicated assembly stubs. Stubs distinguish exceptions for which the CPU pushes an error code from those that do not, then normalize the stack layout to vector, error code, and saved instruction pointer.

A shared handler preserves the general-purpose registers, aligns the kernel stack for the System V AMD64 ABI, and calls the kernel's exception reporter. The controlled breakpoint exception (vector 3) is logged and returns with `iretq` after restoring the saved CPU state; other CPU exceptions remain fatal and halt after reporting. Vectors 32–255 continue to use a generic fatal interrupt handler. Maskable interrupts remain disabled.

The OVMF kernel smoke test deliberately executes `int3` after validating the boot-information structure and memory map. The test therefore exercises the vector-3 IDT gate, normalized assembly entry, saved instruction-pointer reporting, full GPR preservation, and safe return from the breakpoint trap. CI requires the diagnostic marker before continuing to the separate IST1 probe. This is a controlled breakpoint-exception test, not a test of recovery from arbitrary faults.

The IDT uses dedicated stubs for CPU exception vectors 0–31 and a fatal fallback for vectors 32–255. Maskable interrupts remain disabled. This is diagnostic handling, not general recovery: page-fault recovery, interrupt-controller setup, a scheduler, and interrupt enabling are still unimplemented.


## 30. Install a TSS and dedicated double-fault IST stack

The x86-64 kernel now installs its own Global Descriptor Table and 104-byte Task State Segment after entry from the UEFI transition environment.

- The kernel GDT preserves the existing kernel code/data selector values and adds a 16-byte available 64-bit TSS descriptor at selector `0x18`.
- The TSS descriptor encoder validates its base and 20-bit limit. Compile-time assertions verify the architectural TSS size and the IST1 and I/O-map field offsets.
- A dedicated, page-aligned 16 KiB kernel-owned emergency stack is reserved in the kernel image's zero-initialized data segment. IST1 points to its aligned top.
- The IDT double-fault gate (vector 8) uses IST index 1. Maskable interrupts remain disabled.
- The kernel reloads CS and data selectors, executes `ltr`, and verifies the task register contains selector `0x18`.

The OVMF kernel test uses a separate software interrupt at vector `0x81`, also configured to use IST1. Its assembly entry captures the hardware-provided stack pointer, and the C reporter verifies that the pointer lies within the dedicated emergency stack before printing the success marker. This is a synthetic IST stack-switch test; it does **not** simulate a real CPU double fault or prove recovery from a corrupted stack.

Host tests cover the 104-byte TSS layout, IST stack alignment and bounds, descriptor access/type bits, base encoding, and invalid inputs. The BIOS/UEFI build and OVMF test verify the privileged GDT/TSS/IDT setup. There is still no general exception recovery, interrupt-controller setup, scheduler, or interrupt enabling.


## 31. Add a bounded early physical page allocator

The kernel now has a fixed-capacity physical page allocator that consumes the normalized boot memory map. It admits only `STARSTRUCK_MEMORY_USABLE` ranges; reserved, runtime, ACPI, bad, framebuffer, and other non-usable ranges are never added to the free pool.

Before admitting pages, the initializer subtracts caller-supplied reservations. Reservation byte ranges are rounded outward to page boundaries so a partially covered page is excluded in full. The range builder validates alignment, overflow, descriptor ordering, overlap, memory types, and metadata capacity. Adjacent free extents are coalesced.

The allocator uses bounded static metadata rather than heap allocation. Allocation returns one physical page address. Freeing requires page alignment, membership in the initialized managed ranges, and proof that the page is not already free; adjacent extents are coalesced. Invalid frees and double frees are rejected.

This is an early physical allocator only. It does not create a direct physical map, map pages into the kernel virtual address space, allocate page-table structures, or make a returned physical address safe to dereference. Kernel integration and explicit reservation of every live boot artifact are the next step.


## 32. Initialize the physical allocator from the boot handoff

After validating boot-info v2 and the normalized memory map, the x86-64 kernel now initializes the bounded physical page manager. Before initialization, it reserves the kernel image, boot-info structure, normalized memory-map storage, and every optional artifact range currently described by the handoff: framebuffer, initrd, command line, bootloader name, recovery record, crash record, and last-known-good image.

Reservation ranges are checked for nonzero sizes, address overflow, and the lower-canonical physical-address ceiling. The allocator rounds reservations outward to 4 KiB boundaries and admits only normalized `STARSTRUCK_MEMORY_USABLE` entries. The kernel does not allocate or dereference a page from the allocator in this milestone; initialization and accounting are the only live-kernel operations.

The UEFI loader's raw firmware map, loader image, kernel stack allocation (including its guard page), and page-table pool remain classified as reserved or other non-usable memory by the current UEFI memory-map normalizer. They are therefore excluded from the allocator. This milestone does not reclaim those ranges after `ExitBootServices`; reclamation requires a later explicit ownership-transfer design and additional handoff metadata.

The OVMF boot smoke test now requires the physical-allocator initialization marker. Host tests verify that kernel, map, and optional initrd ranges are excluded before the allocator reports free pages, and that unsupported recovery metadata is rejected without dereferencing an unmapped physical pointer.


## 33. Validate physical allocator ownership invariants

The x86-64 physical allocator now exposes a bounded integrity validator. It checks that every range is page-aligned, non-empty, ordered, non-overlapping, and free of arithmetic overflow; that range totals match the recorded page counters; that free and allocated extents are contained within the managed extents; and that free and allocated extents never overlap. It also verifies the accounting identity: managed pages equal free pages plus allocated pages.

The host test suite deliberately corrupts an allocated extent and the free-page counter, confirms that validation rejects both states, restores the values, and verifies the allocator becomes valid again.

The OVMF kernel smoke test now performs a real allocator exercise after boot-handoff initialization: it allocates two distinct physical pages, validates the ownership ledgers, frees the pages in reverse order, and confirms the original free-page count is restored. It never dereferences either physical address. This proves allocation and ownership bookkeeping in the live kernel without pretending that physical pages are already mapped into the virtual address space.


## 34. Map and zero allocated physical pages at runtime

The kernel now extends the active four-level x86-64 identity map for individual physical pages owned by the PMM. A bounded 64-page page-table reserve resides in the kernel's zero-initialized image, which is already identity mapped and reserved by the boot handoff. The runtime mapper uses this reserve only for missing intermediate page-table levels; existing page-table pages are accessed through their established identity mappings.

The mapping interface enforces the following constraints:

- Only page-aligned, lower-half canonical physical addresses currently present in the PMM allocated-page ledger may be mapped.
- New leaves are supervisor-only, writable, non-executable identity mappings. Existing mappings and huge-page collisions are rejected.
- Page-table reserve exhaustion fails closed. No page is returned as usable if the mapping cannot be installed.
- Newly mapped pages are zeroed through a volatile byte loop before the allocation API returns.
- Freeing through the VMM first verifies and removes the exact identity mapping, invalidates that virtual page in the local TLB, and only then returns the page to the PMM. A failed PMM release leaves the page unmapped but still owned, which is a safe leak.
- The host test exercises map, zero, write, unmap, and free; it also rejects mapping an unallocated page and invalid physical addresses. The OVMF kernel test reads back all 4 KiB as zero, writes a test byte, unmaps the page, and verifies allocator ownership is returned.

The runtime table reserve is statically bounded and is not dynamically reclaimed when empty intermediate tables remain. The implementation assumes the current single-processor early-kernel environment with maskable interrupts disabled; SMP requires page-table locking and cross-core TLB shootdowns before this interface can be used concurrently. It does not yet provide arbitrary virtual mappings, demand paging, copy-on-write, user mappings, or a general kernel heap.


## 35. Map allocated physical pages at independent virtual addresses

The early x86-64 VMM now supports mapping a PMM-owned physical page at a separately selected lower-half virtual address. The mapping remains supervisor-only, writable, and non-executable. The unmap operation verifies the exact physical frame and permissions, tolerates hardware-managed accessed/dirty bits, clears the leaf, and invalidates the selected virtual address before the physical page can be released.

The identity-mapping helpers remain available as compatibility wrappers. A new allocate-zeroed-at-address helper allocates a physical page, installs the requested virtual mapping, zeroes the page through that virtual address, and returns the physical frame separately. If mapping fails, the physical allocation is returned to the PMM. The caller must choose an unused virtual address; existing mappings and huge-page collisions fail closed.

The OVMF smoke test now maps a PMM page at a dedicated lower-half test address (64 TiB), reads and verifies all 4 KiB through that virtual address, writes a test byte, then unmaps and frees the physical frame. Host tests independently verify the page-table leaf contains the requested physical frame and that unmapping restores PMM ownership.

This is still a single-CPU early-boot facility, not a virtual-address-space manager. It has no virtual-range reservation allocator, page-table reclamation, user mappings, demand paging, SMP locking, or cross-core TLB shootdowns. The test address is reserved by convention for this smoke test only; a future virtual memory manager must own range selection and collision tracking.


## 36. Add a bounded virtual-address range allocator

The kernel now has a standalone fixed-capacity virtual-address extent allocator for lower-half canonical addresses. It manages virtual ranges independently of physical frames and page-table mappings, so future kernel heap and driver allocations can reserve contiguous virtual space before mapping physical pages.

The allocator:
- Accepts a caller-selected nonzero virtual window and trims partial leading/trailing pages inward.
- Uses bounded metadata (128 free extents and 256 allocated extents) and first-fit contiguous allocation; allocation can return multiple adjacent pages as one extent.
- Rejects zero-sized requests, invalid alignment, arithmetic overflow, noncanonical windows, exhaustion, partial frees, and double frees.
- Keeps free and allocated extents sorted, validates that they are contained in the managed window and never overlap, and checks page-accounting invariants.
- Coalesces adjacent free extents on release, including the full-metadata-capacity case without writing beyond its fixed arrays.

Host tests cover range trimming, first-fit splitting, multi-page allocations, exhaustion, fragmentation, coalescing, invalid windows, overflow, partial release, double free, and allocator invariants.

**Integration boundary:** this allocator reserves virtual address space only. It does not create or remove page-table mappings, allocate physical frames, reclaim empty page tables, or select a process address space. The caller must provide a window that is not already occupied by kernel mappings. It remains single-CPU early-kernel code with no SMP synchronization. The 64 TiB VMM smoke-test address remains outside the allocator's test window and is not implicitly claimed by this allocator.


## 37. Bounded x86-64 kernel heap

The kernel now includes a bounded arena allocator with 16-byte payload alignment and in-arena boundary metadata. Its public interface provides `starstruck_kmalloc`, `starstruck_kcalloc`, `starstruck_kfree`, initialization, and full-heap invariant validation.

The allocator uses contiguous blocks with size and previous-size metadata. It performs first-fit allocation, splits sufficiently large free blocks, coalesces adjacent free blocks on release, zeroes calloc allocations, rejects multiplication/addition overflow, and requires an exact live allocation pointer for free. The heap is caller-supplied; it does not acquire pages itself. Metadata is contained in the supplied arena, so no bootstrap allocator or libc is required.

Host tests cover alignment, splitting and reuse, zero initialization, overflow, exhaustion, invalid/interior pointers, double free, fragmentation, coalescing, and accounting invariants. The heap implementation is also compiled into the freestanding x86-64 kernel image.

**Integration boundary:** the heap is not yet initialized by the live kernel entry path. The current handoff does not yet provide a dedicated, collision-checked heap virtual window with complete physical backing. Initializing it over an arbitrary address would risk overwriting kernel, bootloader, page-table, or device mappings. A later integration change must reserve a virtual range, allocate and map PMM pages, roll back partial failures, and only then pass the mapped arena to heap initialization. The allocator remains single-CPU and has no SMP lock, guard pages, demand paging, or user-space heaps.


## 38. PMM/VMM-backed kernel heap arena

The early heap now receives a bounded 64 KiB arena from a dedicated 16 MiB lower-half virtual window beginning at 0x0000600000000000. The virtual-range allocator reserves the exact page extent; the PMM supplies each physical frame; the VMM maps each frame supervisor read/write and non-executable; and the mapped pages are zeroed before heap initialization. The allocator never dereferences a physical address as though it were a virtual pointer.

Initialization records every reserved range, allocated frame, and installed mapping. If a later allocation, mapping, or heap initialization step fails, cleanup walks the completed work in reverse, unmaps before returning frames, and releases the virtual extent only after all backing frames are safely returned. If cleanup cannot prove a release succeeded, the range and ownership metadata remain reserved for a retry rather than being reused unsafely.

The UEFI runtime smoke test exercises heap allocation, calloc zeroing, free/coalescing validation, then destroys the heap arena and verifies PMM and virtual-range accounting. The 16 MiB window is a bounded early-kernel allocation region, not a process address-space layout. This remains single-CPU code: no SMP locking, demand paging, guard pages, or user heaps are provided. The current test does not claim that all physical/virtual address-space collisions are impossible; each leaf mapping is checked by the VMM and any collision aborts initialization.


## 39. Establish legacy interrupt delivery and a periodic kernel timer

The x86-64 kernel now installs dedicated interrupt gates for the 16 legacy 8259 PIC IRQ vectors (0x20–0x2F), with assembly entry stubs that preserve all general-purpose registers and return through `iretq`. The existing exception vectors remain separate. The PIC is remapped away from CPU exception vectors, and both PICs begin fully masked.

For the first live test, the kernel unmasks only IRQ0. The PIT channel-0 divisor is calculated with checked frequency bounds and rounded integer arithmetic; the test configures a 100 Hz square-wave timer. The IRQ dispatcher increments a volatile tick counter and sends the required master PIC EOI. Cascaded slave IRQs, if later enabled, are acknowledged slave-first and then master.

The OVMF runtime test briefly enables maskable interrupts, waits for at least three timer ticks within a bounded spin loop, disables interrupts again, and masks both PICs. It fails the boot test if the expected ticks do not arrive or if any unexpected IRQ is observed. Host tests cover valid PIT frequencies, divisor bounds, rounding, and invalid arguments.

**Rust port (Dec 2026):** the PIC remap and masks, the end-of-interrupt writes and the PIT divisor and start sequence now live in Rust (`rust/kernel/src/drivers/pic_pit.rs`), declared in `interrupts.h`; `kernel/x86_64/interrupts.c` is removed. `kernel.c` keeps the IRQ dispatch (which device each vector services) and calls the Rust functions for the port writes. Rust host tests check the exact port-write order against the old C sequence, and the divisor matched the old C on 23 million rates.

**Current limits:** this is a legacy PIC/PIT bring-up path for early single-CPU testing, not the final interrupt architecture. Only IRQ0 is unmasked; keyboard and other device IRQs remain masked. There is no APIC/IOAPIC or MSI support, SMP routing, scheduler, preemption, interrupt-safe locking, or general device-driver dispatch yet. Global interrupts are enabled only during the bounded timer smoke test and are disabled immediately afterward.


## 40. Establish a bounded PS/2 keyboard input path

The early x86-64 kernel now has a bounded single-producer/single-consumer scancode queue and a deferred Set-1 decoder. The IRQ-side enqueue operation performs no allocation, formatting, blocking, or key translation. It drops new scancodes when the fixed 127-entry usable queue is full and increments a diagnostic drop counter. Mainline code can consume queued bytes and translate make/break events, left/right modifier state, Caps Lock, extended-key prefixes, and the multi-byte Pause sequence.

The controller layer uses callback-based port I/O and bounded status polling. It disables both ports while probing, drains a limited amount of stale output, checks the controller self-test and first-port test responses, enables Set-2 keyboard mode, and enables the controller's Set-1 translation. Device commands handle ACK and bounded RESEND retries. A missing or nonresponsive controller is treated as an unavailable device rather than a boot-fatal error.

The current kernel probes the controller during the OVMF boot test and reports whether it is available. It initializes the software queue and routes IRQ1 scancodes into it, but deliberately leaves keyboard scanning and the PIC IRQ1 line disabled. Activation is deferred until the kernel has an event loop that can consume input; this prevents enabling a device interrupt with no foreground consumer or enabling global interrupts permanently just to test the keyboard. Host tests cover queue capacity/overflow, make and break events, Shift/Caps Lock, extended prefixes, Pause-sequence consumption, and bounded controller polling.

**Rust port (Dec 2026):** the scancode queue and Set-1 decoder now live in Rust (`rust/kernel/src/drivers/ps2_keyboard.rs`) and `kernel/x86_64/keyboard.c` is removed. `keyboard.h` is unchanged as the C ABI: the Rust driver exports the same four `starstruck_keyboard_*` functions and mirrors the structure layouts, which both sides check at compile time. The existing C tests (`keyboard_test.c`, `terminal_test.c`, `event_loop_test.c`) now link against the Rust archive, Rust host tests cover the same cases plus queue wrap-around and reset, and the port was checked against the old C decoder on two million random bytes with identical events and identical structure bytes. The controller layer and mouse probe (`ps2.c`, `ps2_mouse.c`) are now Rust too (`rust/kernel/src/drivers/ps2_controller.rs`), behind the unchanged `ps2.h` and `ps2_mouse.h`; a randomized side-by-side run against the old C code gave identical results, port writes and structure contents. The mouse packet decoder and the pointer queue and position (`mouse.c`, `pointer.c`) followed (`drivers/ps2_mouse.rs`, `drivers/pointer.rs`), behind the unchanged `mouse.h` and `pointer.h`; three million random packet bytes plus two million random pointer moves gave identical events, queue contents and positions against the old C code.

**Current limits:** this is an early PS/2/Set-1 input foundation, not a complete input subsystem. It does not provide USB HID, mouse input, key-repeat policy, layout selection, Unicode/IME input, SMP-safe queues, or an interactive kernel console. Modern systems without an i8042-compatible controller will report PS/2 unavailable and require a later USB HID path.


## 41. Add bounded terminal line discipline

The kernel now has a small terminal input line discipline above the keyboard decoder. It accepts printable ASCII make events, supports backspace, completes a line on Enter, and supports Ctrl+C to cancel the current line. The fixed input buffer holds at most 255 characters plus a terminating NUL. Input is ignored while a completed line awaits consumption, preventing a second command from overwriting the first.

The keyboard polling helper consumes at most a caller-specified budget, capped at 32 events per call, so a future foreground event loop can service input without allowing an unbounded drain to monopolize execution. Completed lines are copied to caller-owned storage only when the destination capacity is sufficient; otherwise the pending line remains intact. Host tests cover editing, cancellation, non-printable and release-event filtering, buffer limits, destination sizing, and keyboard-to-terminal polling.

**Current limits:** this is line editing and input buffering, not a full terminal emulator or shell. It has no display renderer, cursor management, ANSI escape handling, command history, Unicode, echo policy, process model, or scheduler integration. The PS/2 device remains disabled until a foreground loop and safe interrupt activation are added.


## 42. Add a bounded foreground event loop

The kernel now has a non-blocking foreground event-loop step above the keyboard queue and terminal line discipline. Each pass consumes no more than 32 decoded keyboard events and dispatches at most one completed input line to a caller-supplied handler. The handler receives a temporary, NUL-terminated copy and its exact length. The loop tracks successfully dispatched lines and safely ignores missing loop, keyboard, or terminal state.

The event loop deliberately performs one bounded pass rather than blocking or enabling interrupts itself. This makes it suitable for deterministic tests and provides a scheduling boundary for future console, timer, and device work.

**Current limits:** the event-loop module is host-tested but is not yet wired into the UEFI kernel's final boot path. It does not enable PS/2 scanning, unmask IRQ1, execute shell commands, render or echo text, sleep, schedule tasks, or provide SMP synchronization. Hardware interrupt activation remains deferred until the runtime is changed from its current smoke-test-and-halt flow to a persistent foreground session.


## 43. Add a bounded shell command dispatcher

The kernel now has a small command-table dispatcher above the terminal event loop. It parses one completed line without allocating memory, identifies the command token, trims surrounding spaces and tabs from the argument slice, and invokes only a caller-registered handler. Command names are matched exactly, so a prefix such as `echoes` cannot accidentally invoke `echo`.

The dispatcher reports empty input, unknown commands, invalid command-table entries, and handler failures as distinct results. It does not provide built-in commands or assume a console output device; command handlers remain responsible for their own policy and I/O. Host tests cover whitespace handling, empty arguments, exact command matching, unknown commands, handler errors, and invalid inputs.

**Current limits:** the dispatcher is a host-tested component and is not yet connected to the UEFI kernel's final boot path. There is still no framebuffer handoff, text renderer, shell prompt, command history, process execution, or persistent interactive session. The PS/2 controller remains disabled until display output and safe foreground input activation are ready.


## 44. Discover and hand off the UEFI framebuffer

The UEFI loader now locates the active Graphics Output Protocol (GOP) mode without changing the firmware-selected mode. It copies the framebuffer physical base, byte size, visible resolution, pixels-per-scanline, pixel format, and channel masks into boot-info v2. RGBX, BGRX, and explicit bitmask layouts are recognized; BLT-only and unsupported formats are rejected without preventing the diagnostic boot path from continuing.

Before handoff, the loader validates the geometry, stride, minimum backing size, physical range, pixel masks, and lower-canonical address limit. It rounds the framebuffer extent to pages and includes it in the initial identity-mapping plan as writable, non-executable memory. The framebuffer is also reserved from the physical page allocator. If GOP is absent or the mode is unsupported, the framebuffer flag remains clear and the kernel continues without a display surface.

The kernel validates the framebuffer metadata before accepting boot-info. Host tests cover supported formats, invalid stride and size, unaligned physical bases, unsupported formats, overlapping channel masks, page rounding, and optional handoff mapping.

**Current limits:** this milestone only establishes a safe framebuffer handoff. It does not draw pixels, implement a font or terminal renderer, change display modes, configure cache attributes, provide a compositor, or enable GPU acceleration. The framebuffer mapping currently uses conservative page-table attributes; write-combining policy and a renderer are separate follow-up work.


## 45. Add the first CPU framebuffer renderer

The x86-64 kernel now includes a bounded CPU-only 2D renderer for the validated GOP framebuffer. It supports RGBX, BGRX, and arbitrary non-overlapping bitmask channels; checks the mapped byte extent; respects pixels-per-scanline; clips off-screen drawing; and provides pixel, fill, alpha blend, rounded rectangle, vertical gradient, and a compact 5x7 uppercase/digit text renderer.

The first boot splash uses a blue sky gradient, soft sun, layered green landscape, and a centered translucent glass shelf with five glossy application placeholders with vertically mirrored, fading icon reflections. It is intentionally a visual bring-up screen, not the final interactive desktop. The layout establishes the Aero/Frutiger Aero direction while the window manager, Start menu, taskbar behavior, file explorer, browser, terminal application, and app store remain future work.

The renderer is invoked only when the bootloader has supplied a validated framebuffer and the handoff page tables include its identity mapping. If GOP is unavailable, the kernel skips rendering and retains serial diagnostics. Host tests exercise pixel channel ordering, bitmask conversion, clipping, fill, alpha blending, rounded rectangles, text, and rejection of undersized mappings.

**Current limits:** drawing is synchronous CPU work; there is no GPU acceleration, double buffering, vsync, damage tracking, font shaping, input-driven UI, compositor, or window system. The framebuffer mapping uses the current conservative page attributes; cache policy and a real display driver remain separate work.


## 46. Add Aero window chrome and a bounded software compositor

The 2D renderer now draws a Windows 7 Aero-inspired glass window for the desktop preview. It includes a translucent blue title bar, bright glass edge, soft shadow, rounded frame, and colored window-control indicators. The boot preview places this sample window above the Frutiger Aero landscape and centered glass application shelf on displays large enough to show the full composition.

A separate host-tested software compositor manages up to 16 caller-owned ARGB surfaces. It supports bounded surface validation, clipping, per-pixel alpha and surface opacity, stable insertion order, raising a surface, removing a surface, and full state validation. It does not allocate surface memory; owners must keep backing buffers alive while registered. The compositor uses the existing framebuffer renderer for final pixel blending. Each present call preflights visible surface area and rejects a frame above a 16,777,216-pixel work budget before drawing anything, preventing an unexpectedly large surface stack from monopolizing the CPU.

**Current limits:** the compositor is not yet wired into the kernel boot path or a user-space process model. It has no damage tracking, background blur, double buffering, vsync, input routing, window dragging, minimize/maximize behavior, or application lifecycle. The rendered Aero window is a visual prototype, not an interactive desktop window.


## 47. Add a bounded PS/2 mouse packet decoder

The x86-64 input foundation now includes a host-tested decoder for the standard three-byte PS/2 mouse packet format. It waits for the first-byte synchronization bit, decodes signed relative X/Y movement, converts the PS/2 upward-positive Y axis into screen-oriented downward-positive coordinates, and reports left, right, and middle button state plus changed-button bits.

Packets with hardware-reported X/Y overflow are discarded and counted rather than converted into misleading pointer movement. The caller must feed bytes in device order; an incomplete packet remains buffered until its remaining bytes arrive. Empty packets do not create events, and the decoder uses fixed storage with no allocation or unbounded work. The host test covers framing, signed movement, Y inversion, button transitions, overflow handling, and no-op packets.

**Current limits:** this is a packet-decoding component only. The kernel does not yet enable the PS/2 auxiliary port, configure a mouse, unmask IRQ12, poll mouse data, queue mouse events, or draw a cursor. Those steps are deferred until the foreground event loop is wired into a persistent kernel session and interrupt activation can be kept safe. USB HID and wheel/five-button mouse extensions are also not implemented.


## 48. Add bounded PS/2 auxiliary mouse initialization

The PS/2 controller now has a separately testable auxiliary-port initialization routine. It disables the second port before setup, enables its clock, reads and updates the controller configuration, verifies the second-port interface, and sends bounded mouse commands with ACK/RESEND handling. It requests device defaults and reads the device ID.

Only device ID 0 (the standard three-byte mouse packet format) is accepted by this stage. Wheel and five-button device IDs are rejected because their extended packet formats are not yet implemented. Every status wait is bounded by the existing PS/2 poll limit. On failure, the routine attempts to disable the auxiliary port again.

**Interrupt and runtime boundary:** the routine clears the controller's IRQ12-enable bit and leaves mouse scanning disabled with the F5 command. It does not unmask PIC IRQ12, enable global interrupts, poll mouse data, or attach the packet decoder to the event loop. Hardware access is not performed by the host tests; a callback-driven mock validates command ordering, device identification, port-test failure, unsupported device IDs, and safe failure state.


## 49. Add a bounded pointer event queue and cursor state

The input layer now has a fixed-capacity single-producer/single-consumer queue for decoded mouse events. The interrupt-side producer can enqueue movement and button-state changes without allocation or rendering work; the foreground consumer drains events later. The queue holds 63 events and increments a dropped-event counter when full.

A separate pointer-state helper initializes the cursor at the display center, applies relative movement using widened arithmetic, clamps coordinates to the framebuffer bounds, and tracks current button state. Host tests cover FIFO behavior, queue saturation, index wrap-around, null arguments, coordinate clamping, and button updates.

**Current limits:** neither the queue nor pointer state is connected to IRQ12, the foreground event loop, compositor, or framebuffer cursor renderer. The mouse remains inactive at boot. The queue assumes exactly one producer and one consumer on the current single-CPU design; it is not an SMP queue and has no lock-free multi-producer guarantees.


## 50. Route pointer events through the foreground event loop

The foreground event loop can now optionally attach a pointer-event queue and a foreground-owned pointer state. Each non-blocking pass processes keyboard events first, then drains pointer events using the remaining portion of the same 32-event maximum budget. Pointer coordinates and button state are updated only in foreground context, not in the interrupt producer.

The existing keyboard-only initialization remains compatible: pointer routing is optional and detached by default. Host tests verify pointer attachment validation, bounded draining across multiple passes, cursor movement, and button-state updates.

**Current limits:** no IRQ12 handler feeds this queue yet, the PS/2 mouse remains disabled, and the event loop is still not called from a persistent boot session. There is no cursor drawing or desktop hit-testing in this change. The event loop remains a host-tested component until the kernel's final boot path is changed from smoke-test-and-halt to a controlled foreground session.


## 51. Add an Aero-style software pointer cursor

The 2D framebuffer renderer now exposes a bounded pointer-cursor drawing primitive. It renders a compact arrow with a subtle offset shadow, dark outline, and bright glass-white interior. The fixed 12-by-18 bitmap is clipped by the existing pixel writer, and coordinate arithmetic is guarded against signed overflow near the upper integer boundary.

Host tests verify the outline and interior pixel encoding, negative-coordinate clipping, and rejection of extreme positive coordinates.

**Current limits:** the cursor is a drawing primitive only. It is not yet rendered by the live boot path, moved from pointer state, or redrawn with background restoration/damage tracking. It is not an interactive cursor until the pointer event loop and compositor are connected to a persistent graphical session.


## 52. Add bounded Aero desktop layout and hit testing

A fixed geometry helper now computes the preview's glass shelf, five dock icon bounds, centered Aero window, titlebar, and three window-control hit regions from the framebuffer dimensions. Hit testing prioritizes window controls and window surfaces before dock icons, matching the renderer's current draw order when the compact preview causes overlap.

The helper returns semantic targets for the five dock slots, close/minimize/maximize controls, titlebar, and window body. It performs no rendering, allocation, application launch, or window-state mutation. Host tests cover 1280x800 and compact 640x400/320x200 layouts, all three window controls, titlebar/body classification, dock slots, and invalid dimensions.

**Current limits:** these are hit-test results only. They are not yet consumed by a live pointer click handler, and window dragging, minimize/maximize/close behavior, dock application launch, and focus management are not implemented.


## 53. Route masked PS/2 mouse IRQ data into the pointer queue

The x86-64 kernel now owns the mouse packet decoder and pointer-event queue, initializes both before probing input hardware, and has an IRQ12 (vector 0x2C) dispatch path. The handler checks that the controller output buffer contains auxiliary-device data and that timeout/parity error bits are clear, feeds one byte to the bounded three-byte decoder, and enqueues only complete pointer events. The existing PIC dispatcher acknowledges the slave PIC before the master PIC.

The boot-time probe now attempts bounded auxiliary-port initialization after keyboard setup and reports whether a standard mouse was detected. The kernel links the mouse decoder, controller initializer, and pointer queue into the UEFI test image.

**Critical safety boundary:** IRQ12 remains masked, mouse scanning remains disabled with F5, and global interrupts are disabled after the bounded PIT smoke test. The new IRQ path is installed but cannot run during normal boot yet. The event loop is still not invoked by a persistent session, and no live cursor or dock interaction is claimed. IRQ12 activation is deferred until the persistent foreground session is integrated and tested end-to-end.


## 54. Start a persistent keyboard and pointer session

The synthetic IST1 probe now preserves all general-purpose registers and returns with IRETQ after validating the emergency stack, instead of halting the kernel. The UEFI kernel then initializes a foreground event loop, terminal line discipline, pointer state, desktop hit-test layout, and a framebuffer cursor with saved-background restoration.

PS/2 activation is explicit and ordered: controller IRQ bits are configured while PIC lines are masked; keyboard and mouse scanning are enabled only for devices that passed initialization; controller IRQ bits are reconciled with successful scanning; then only PIT IRQ0, available keyboard IRQ1, and available mouse IRQ12 are unmasked. IRQ12 also requires the master PIC cascade line. The foreground loop processes bounded keyboard and pointer batches and uses HLT when no events are pending. Mouse button transitions are routed through desktop hit testing, and terminal lines are surfaced through the debug console.

If the PS/2 controller or a device is unavailable, that device stays disabled and the session still starts. If final controller IRQ configuration fails, both input sources remain PIC-masked. No unrelated legacy IRQ lines are enabled.

**Current desktop limitations:** this is the first persistent input session, not a complete desktop environment. Dock hits and window-control hits are detected and logged, but do not yet launch applications or change window state. The cursor moves over the static Aero preview; there is no damage-tracked compositor presentation, window dragging, focus management, visible terminal rendering, File Explorer, Browser, or App Store implementation. USB HID, APIC/IOAPIC, SMP synchronization, and multi-device input are not implemented.


## 55. Add an Aero desktop window manager state machine

A host-tested window manager now maps the four primary dock slots to File Explorer, Browser, Terminal, and Store application identities. It tracks the active application, visibility, minimize/maximize state, restore geometry, and titlebar drag offsets. Window close and minimize hide the window; maximize toggles between a bounded work area and the saved rectangle; titlebar dragging clamps the window within the display.

Window geometry updates are synchronized with the desktop hit-test layout, so subsequent pointer events target the moved or maximized window controls correctly. Host tests cover dock activation, maximize/restore, dragging, release, minimize/reopen, close, and invalid arguments.

**Current limits:** this PR implements window state and hit testing, not application rendering or application functionality. The manager is not yet connected to the live kernel pointer callback. Dock slots do not yet launch actual File Explorer, Browser, Terminal, or Store processes, and window changes are not yet redrawn on the framebuffer.

## 56. Render live Aero app windows and connect dock actions

The live desktop now redraws the Frutiger Aero background and glass shelf separately from the boot-preview window. The pointer event path is connected to the window manager: dock slots select File Explorer, Browser, Terminal, or Store; close and minimize hide the active window; maximize/restore updates its bounds; and titlebar dragging moves it within the display. The renderer redraws the affected desktop state and restores the cursor over the new frame.

The first app surfaces are intentionally labeled as early placeholders: File Explorer reports that filesystem operations are not implemented, Browser reports that its engine is not implemented, and Store reports that the app catalog is still pending. The Terminal window accepts keyboard input and implements help, about, clear, and echo, with the current input and command result drawn in the window.

**Current limits:** the filesystem, browser engine, package manager/catalog, process isolation, window focus, multiple simultaneous windows, compositor damage tracking, and full terminal scrollback are not implemented. These are visible application shells, not complete replacements for the requested system applications.

## 57. Add a bounded volatile in-memory filesystem

The first VFS layer uses a fixed table of 64 nodes, 32-byte names, and 256-byte file contents. It supports directories, files, absolute-path lookup, repeated separators, `.` and `..` traversal, create-directory, create-file, bounded reads/writes, and directory enumeration. Initialization creates `/home`, `/system`, `/apps`, `/welcome.txt`, and `/system/readme.txt`.

All storage is statically bounded; there is no heap allocation, disk driver, on-disk format, journaling, permissions model, symlinks, deletion, rename, or concurrent access. The filesystem is volatile and its contents disappear on reboot. Host tests cover nested paths, directory enumeration, file I/O, duplicate names, invalid paths, capacity limits, and buffer sizing.

## 58. Connect the VFS to File Explorer and Terminal

The persistent desktop session now initializes the volatile VFS before opening the desktop. File Explorer displays the root directory entries, and the Terminal shell adds `ls`, `mkdir`, `touch`, `cat`, and `write` alongside `help`, `about`, `clear`, and `echo`. File creation and writes update the Explorer listing when it is opened; directory paths are absolute, and file content remains bounded by the VFS limits.

This is an in-memory filesystem only. File and directory changes are lost on reboot, Explorer currently shows a bounded root listing without interactive directory navigation, and the terminal displays a single status/output line rather than scrollback. There is no disk persistence, mount system, permissions, deletion, rename, or concurrent access yet.

## 59. Interactive File Explorer navigation

The File Explorer now renders the current absolute path and a bounded list of VFS entries. Left-clicking a directory opens it, the Up One Level row navigates to its parent, and left-clicking a file reads its contents into the desktop status/output line. The click handler validates the constructed file path before reading and refreshes the listing after navigation. The view displays at most seven entries per page; scrolling and pagination are not implemented yet. The filesystem remains volatile RAM storage.

## 60. Create files and folders from File Explorer

The Explorer toolbar includes New Folder and New File actions. They create empty entries in the currently open VFS directory using bounded, automatically incremented names, then refresh the visible directory listing. Creation attempts are capped at 64 per click and fail visibly when the VFS is full or no unique name can be allocated. The UI remains a prototype: there is no rename, delete, drag-and-drop, selection, file editor, or persistent disk storage.

Terminal navigation also supports `cd /absolute/path` and `pwd`. `cd` validates that the target exists and is a directory before updating the Explorer's current path; omitting its argument returns to `/`. `ls` now enumerates against the full fixed VFS capacity, although its single-line terminal display remains intentionally short and may truncate long listings.

## 61. Bounded terminal scrollback

The Terminal now maintains an eight-line circular output history with 63 printable bytes per line and a 512-byte maximum write per call. Long output is split into 63-byte display lines; when the eight-line history fills, the oldest lines are overwritten. The Aero terminal window renders the retained lines beneath the current input. `clear` resets the history, and file reads preserve their full bounded contents in the scrollback rather than truncating to the one-line status field. This is a small kernel-owned console buffer, not a PTY or multi-session terminal system.


## 62. Publish and validate the live bootstrap stack in boot-info v4

The UEFI handoff ABI is now version 4. It appends the physical base and size of the usable kernel bootstrap stack; the leading guard page is excluded from those fields. Both the initial boot-information build and the final-memory-map retry path derive these values from the validated UEFI stack allocation.

Before using the stack as a scheduler context, the x86-64 kernel now:
- Confirms its live RSP lies inside the reported usable stack range.
- Confirms the stack and its preceding guard page are covered by reserved memory-map entries.
- Rejects overlap between the complete guard-plus-stack allocation and the kernel, frame metadata, memory map, boot information, framebuffer, and optional boot artifacts.
- Verifies the usable stack is identity-mapped writable and non-executable.
- Initializes a dedicated bootstrap task-context descriptor using the validated stack bounds.

This prepares the currently executing kernel context for a future cooperative scheduler. It does not switch contexts, activate task scheduling, or enable preemption. The guard page is still protected by the handoff page-table builder's omission rule; a later kernel-side mapping audit can independently verify its absence from the active page tables.

## 63. Boot-info v5: 4-byte frame metadata records

The UEFI handoff ABI is now version 5. The structure layout is unchanged; what changed is the size of each record in the frame-metadata region, from 8 bytes to 4 (`STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE` in `boot/include/boot_info.h`). The loader sizes the region with that constant, and the kernel checks `frame_metadata_capacity * 4 <= frame_metadata_size`. On the 2 GiB reference machine this returns about 2 MiB to programs.

The version number changed because a v4 kernel reading a v5 region would misread every record. A loader and kernel from different versions refuse the handoff with a version error instead of booting with a misread table. They are built, signed and updated together, so this is expected not to happen in practice; a future known-good rollback entry must keep a matching loader and kernel pair.
