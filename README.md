# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted, privacy-first, performance-first desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Meet Fyxa

<img src="assets/brand/fyxa/fyxa-standing.png" alt="Fyxa, the StarstruckOS mascot: a white robot bunny girl with cyan-striped ears and glowing blue eyes" width="180" align="right">

**Fyxa** is the StarstruckOS mascot, a robot bunny girl brought over from the [Sysfix](https://github.com/Guts-Bolts/Sysfix) project. She waves hello in the welcome window, keeps you company in Settings (About, Fyxa and Updates), and will greet you on the first-boot setup screens. Her art is in [`assets/brand/fyxa`](assets/brand/fyxa).

<br clear="right">

## Core principles

- **Privacy by default:** no mandatory account, telemetry, cloud AI, advertising identifiers, or hidden data collection. Local operation is the baseline.
- **Maximum sustainable performance:** extract the best measurable performance from supported hardware without compromising correctness, stability, or safety.
- **User control:** Fyxa can analyze and recommend system or hardware tuning, but firmware changes, XMP/EXPO, clocks, voltage, and power-limit changes require explicit approval and rollback planning.
- **AI stays out of the kernel:** Fyxa runs in isolated user space or the independent Sentinel recovery environment. It is never a ring-0 dependency.
- **Process isolation:** user memory, kernel mappings, and privileged operations follow explicit address-space ownership and mapping-lifetime rules. See the [address-space architecture](docs/architecture/address-spaces.md).

See the [cooperative scheduler contract](docs/architecture/cooperative-scheduler.md), which defines the safety requirements for connecting the existing task/context primitives. This is an implementation plan, not a claim that multitasking is active.\n\nSee the [privacy architecture](docs/architecture/privacy.md), [performance engineering policy](docs/architecture/performance.md), and [hardware management and Fyxa optimization policy](docs/architecture/hardware-management.md).\n\nAdministrative access is designed around a default-deny privileged broker and a familiar `sudo` client; package distribution will use a native pacman-style `spm` workflow rather than importing DNF/RPM. See the [privilege management architecture](docs/architecture/privilege-management.md) and [package management architecture](docs/architecture/package-management.md). These are target designs, not yet implemented features.

See the [Rust-first implementation and low-memory performance policy](docs/architecture/rust-first-performance.md) for language boundaries, migration sequencing, RAM targets, and evidence required for performance claims.\n\n## Bootloader and recovery architecture

StarstruckOS is developing a first-party modular bootloader. The target architecture uses a native x86-64 UEFI entry path, a shared boot core, a versioned kernel handoff ABI, validated ELF64 kernel loading, and a separately maintained legacy BIOS compatibility path.

**Fyxa Sentinel** is the planned independent recovery subsystem. It is designed to boot separately from a failed primary kernel, diagnose boot failures and crashes, and perform bounded, verifiable repairs with rollback protection. Its CPU inference path is the baseline; GPU acceleration is optional. A minimal RAM-resident recovery mode and deterministic diagnostics remain available when AI inference cannot run.

See the [bootloader architecture](docs/architecture/bootloader.md), [boot information ABI](boot/include/boot_info.h), [Fyxa Sentinel recovery architecture](docs/architecture/fyxa-sentinel.md), and [Fyxa integration plan](docs/architecture/fyxa.md).

The current BIOS implementation remains an experimental 16-bit/32-bit bootstrap. The first native x86-64 UEFI application is now being developed separately. Neither path is production-ready or suitable for installation on real hardware.

## Current bootstrap targets

### Legacy BIOS

The initial BIOS experiment uses a 512-byte boot sector, a custom second stage, A20/GDT setup, 32-bit protected mode, a freestanding C kernel, VGA text output, and COM1 diagnostics.

Build and run with WSL2/Linux:

    make
    make run
    make test

### UEFI

The UEFI foundation builds a native x86-64 EFI application at build/BOOTX64.EFI. It locates its boot volume, reads a bounded configuration file, and emits diagnostics. The automated OVMF test creates a temporary FAT EFI System Partition and boots the removable-media fallback path.

    sudo apt install -y gnu-efi gcc make qemu-system-x86 ovmf dosfstools mtools fdisk e2fsprogs exfatprogs
    make uefi-app
    make test-uefi

This is an EFI application smoke test, not yet a kernel loader. ELF64 loading, ExitBootServices, the boot menu, and kernel handoff remain future work.

## Current technical boundaries

- Legacy BIOS remains 32-bit protected mode.
- UEFI currently enters a minimal x86-64 EFI application; it does not load or execute the kernel.
- No full filesystem, paging, IDT, exception handlers, hardware drivers, user mode, or multitasking yet.
- Boot-state and crash/recovery components currently validate data contracts; they do not yet implement persistent storage, a panic handler, or an executable recovery environment.
- Privacy and hardware-tuning documents define architectural requirements; they are not claims that all controls are implemented.
- Experimental educational software only. Do not install on physical hardware or use it as a daily-driver OS.

## Roadmap

For the verified implementation status, prioritized milestones, and acceptance criteria, see the [detailed development roadmap](docs/ROADMAP.md).

- [x] Define a from-scratch BIOS boot chain and freestanding kernel scaffold.
- [x] Add COM1 serial diagnostics and BIOS QEMU boot smoke tests.
- [x] Define boot ABI, boot-state, crash-record, and recovery-validation contracts.
- [x] Establish privacy-first, performance-first, and hardware-management principles.
- [ ] Complete and validate the x86-64 UEFI application foundation under OVMF.
- [ ] Add a boot menu, bounded configuration parser, and boot selection.
- [ ] Implement the x86-64 ELF kernel loader and kernel handoff.
- [ ] Implement ExitBootServices, memory-map handoff, and kernel entry.
- [ ] Add an IDT, CPU exception handlers, and a panic path.
- [ ] Discover the firmware memory map and implement physical memory allocation.
- [ ] Add paging, a kernel heap, timer, and keyboard drivers.
- [ ] Build a shell and basic user-mode execution.
- [ ] Design and implement a filesystem, process scheduler, IPC, and networking.
- [ ] Implement boot-state persistence, boot-attempt tracking, health confirmation, and a known-good boot entry.
- [ ] Build the independent Fyxa Sentinel recovery image and deterministic diagnostics.
- [ ] Add crash capture, recovery handoff, transactional repairs, rollback, and protected recovery storage.
- [ ] Implement local hardware inventory, telemetry, and reproducible benchmarks.
- [ ] Add Fyxa bottleneck analysis and user-authorized tuning recommendations.
- [ ] Add validated, hardware-specific performance controls and stability testing.
- [ ] Integrate Fyxa CPU inference with optional GPU acceleration in recovery user space.
- [ ] Build the graphical shell and application framework.
- [ ] Establish reproducible performance baselines for every major subsystem.

## Project principles

- Keep the kernel small and privileged code minimal.
- Design for measurable performance, not speculative micro-optimization.
- Preserve a safe portable baseline and gate CPU-specific optimizations by detected features.
- Keep telemetry and AI local by default; make network transfers explicit and permissioned.
- Let AI propose typed repair and tuning plans; deterministic policy and repair code authorize and execute them.
- Make privileged operations explicit, auditable, transactional, and permission-checked.
- Preserve a verified recovery path and never overwrite the last known-good image during an update.
- Develop in small milestones that can be tested in an emulator.
- Never test experimental boot code against the host's physical disk.

## System audio

StarstruckOS includes an original electric-guitar sound theme for startup, shutdown, USB/device events, errors, warnings, notifications, task completion, battery alerts, screenshots, volume feedback, and the system bell. The five-second startup composition is the default; alternate startup takes and lossless masters are retained. Audio is generated reproducibly from the composition sources in audio/source/ rather than stored as opaque binary blobs in Git.

Install build dependencies with sudo apt-get install -y python3-numpy python3-scipy ffmpeg. Run make audio-assets to generate the theme, make test-audio to validate it, and make install-audio DESTDIR=/tmp/starstruckos-root to stage it into a target root filesystem. See the audio integration guide at docs/AUDIO.md.

The current kernel and UEFI milestones do not yet include an audio driver, sound server, graphical session, or user-session manager. The theme and optional user-session startup service are integrated without adding audio work to the kernel or boot path. Missing audio hardware or playback services never prevent boot.

