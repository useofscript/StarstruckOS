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
4. **Kernel handoff**: a versioned, architecture-specific ABI describing the loaded kernel and discovered platform state.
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

boot/include/boot_info.h defines the initial versioned handoff contract. It uses fixed-width integer fields and physical addresses represented as 64-bit integers, not firmware-owned pointers.

The contract carries:
- ABI version and structure size.
- Firmware boot mode and feature flags.
- Kernel physical base, loaded size, and entry address.
- A normalized memory map with explicit entry size and count.
- Framebuffer address, dimensions, pitch, and pixel format when available.
- ACPI RSDP and SMBIOS entry-point physical addresses when discovered.
- Optional initrd and command-line ranges.
- Bootloader identity and version.

Memory-map entries are normalized by the bootloader. They are not raw EFI memory descriptors and must not be interpreted as such. The ABI is append-only within a version where possible; incompatible changes require a new version. The kernel checks both version and structure size before reading optional fields.

All addresses are physical addresses unless a field explicitly says otherwise. The kernel must not assume firmware services remain callable after handoff.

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

## 7. User experience requirements

The default boot experience should be quiet and predictable.

- Automatically boot the default entry after a configurable timeout.
- Provide keyboard navigation, a visible countdown, and a clear selected-entry state.
- Offer normal boot, recovery boot, and firmware setup/reboot options only when the platform supports them.
- Remember the last known-good entry only after the kernel reports a successful boot through a future, explicitly designed mechanism. Do not infer success from merely transferring control.
- Keep advanced options available without exposing them as mandatory steps.
- Provide a serial diagnostic mode and a readable on-screen error summary.
- Use stable error codes with a short human-readable explanation and a suggested safe next action.
- Never silently rewrite partition tables, NVRAM boot order, Secure Boot keys, or user data.
- Configuration errors must fall back to safe defaults where possible rather than leaving the machine at an unexplained blank screen.

The first implementation may use a text menu. A graphical menu is optional and must not become a boot dependency.

## 8. Configuration

Use a small, documented, versioned text configuration format. The parser must be bounded and reject unknown critical syntax clearly. Configuration should support:

- Default entry and timeout.
- Named boot entries.
- Kernel path, optional initrd path, and kernel command line.
- Recovery entries.
- Per-entry safe-mode flags.

Themes and visual customization belong in a later presentation layer. They must not complicate the trusted image-loading path.

## 9. Security model

- Treat configuration, kernel images, initrds, filesystem metadata, and firmware tables as untrusted input.
- Bounds-check every read and arithmetic operation.
- Keep parsing code small and fuzzable.
- Do not disable Secure Boot or modify trust databases automatically.
- Secure Boot support must verify signatures according to a documented trust policy; a successful file read is not authentication.
- Keep cryptographic verification and key-management policy separate from UI code.
- Do not expose arbitrary memory writes, shell execution, or unrestricted firmware-variable editing through the boot menu.
- Provide a recovery path that does not require network access.
- Avoid loading third-party modules until a signed-module and compatibility policy exists.

## 10. Diagnostics and error handling

Errors should identify the phase and stable code, for example:

- BOOT-E001: no supported boot volume found.
- BOOT-E010: configuration invalid; defaults used.
- BOOT-E020: kernel file not found.
- BOOT-E021: kernel image malformed or unsupported.
- BOOT-E022: kernel segment violates loading policy.
- BOOT-E030: memory map unavailable.
- BOOT-E031: unable to exit firmware boot services.
- BOOT-E040: no usable display; serial diagnostics remain available.

Diagnostics must avoid dumping secrets or arbitrary memory contents. Debug output can be more verbose, but the normal screen should explain what happened and what the user can safely try.

## 11. Performance requirements

- Avoid unnecessary device scans; use firmware-provided handles and protocols first.
- Read files in bounded, efficient operations.
- Avoid repeated parsing and redundant copies of large images.
- Keep the normal menu path responsive and low overhead.
- Measure firmware-to-kernel time separately from kernel initialization time.
- Do not trade validation, memory safety, or recovery behavior for small boot-time gains.

## 12. Verification plan

The bootloader is not considered reliable based on a successful build alone.

Automated tests should cover:
- ELF header and program-header validation, including malformed and overflow cases.
- Configuration parser bounds, invalid syntax, defaults, and timeout behavior.
- Memory-map normalization and ABI version/size checks.
- Kernel segment loading and zero-fill behavior.
- UEFI boot under OVMF in QEMU, including missing and malformed kernel cases.
- Legacy BIOS boot under SeaBIOS in QEMU when the compatibility adapter is maintained.
- Repeated cold boots and recovery selection.
- Secure Boot enabled/disabled behavior once signature verification is implemented.

Every test report must distinguish compilation, unit tests, emulator boot, and real-hardware validation. Passing one does not imply the others.

## 13. Implementation milestones

1. **Contract and design**: versioned boot ABI, architecture, error model, and test plan. (This change.)
2. **UEFI hello/diagnostic application**: build a native x86-64 EFI executable, discover the boot volume, and display a stable diagnostic screen under OVMF.
3. **Kernel loading**: bounded ELF64 parser/loader, initrd support, and handoff structure population.
4. **ExitBootServices and kernel entry**: robust memory-map retry, transition to kernel, and serial confirmation.
5. **Boot menu and configuration**: default/recovery entries, timeout, keyboard navigation, and clear error handling.
6. **BIOS compatibility adapter**: preserve legacy support without coupling it to the UEFI implementation.
7. **Security and polish**: signed image policy, recovery tooling, themes, and broader hardware testing.

No milestone should be described as universal or production-ready until its supported hardware and test matrix are published.
