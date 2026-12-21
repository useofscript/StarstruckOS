# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted, privacy-first, performance-first desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Meet Fyxa

<img src="assets/brand/fyxa/fyxa-standing.png" alt="Fyxa, the StarstruckOS mascot: a white robot bunny girl with cyan-striped ears and glowing blue eyes" width="180" align="right">

**Fyxa** is the StarstruckOS mascot, a robot bunny girl brought over from the [Sysfix](https://github.com/Guts-Bolts/Sysfix) project. She waves hello in the welcome window and appears in Settings (About, Fyxa and Updates). The first-boot setup screens are not integrated yet. Her art is in [`assets/brand/fyxa`](assets/brand/fyxa).

<br clear="right">

## Core principles

- **Privacy by default:** no mandatory account, telemetry, cloud AI, advertising identifiers, or hidden data collection. Local operation is the baseline.
- **Maximum sustainable performance:** extract the best measurable performance from supported hardware without compromising correctness, stability, or safety.
- **User control:** Fyxa can analyze and recommend system or hardware tuning, but firmware changes, XMP/EXPO, clocks, voltage, and power-limit changes require explicit approval and rollback planning.
- **AI stays out of the kernel:** Fyxa runs in isolated user space or the independent Sentinel recovery environment. It is never a ring-0 dependency.
- **Process isolation:** user memory, kernel mappings, and privileged operations follow explicit address-space ownership and mapping-lifetime rules. See the [address-space architecture](docs/architecture/address-spaces.md).

See the [cooperative scheduler contract](docs/architecture/cooperative-scheduler.md), which defines the safety requirements for connecting the existing task/context primitives. This is an implementation plan, not a claim that multitasking is active.

See the [privacy architecture](docs/architecture/privacy.md), [performance engineering policy](docs/architecture/performance.md), and [hardware management and Fyxa optimization policy](docs/architecture/hardware-management.md).

Administrative access is designed around a default-deny privileged broker and a familiar `sudo` client; package distribution will use a native pacman-style `spm` workflow rather than importing DNF/RPM. See the [privilege management architecture](docs/architecture/privilege-management.md) and [package management architecture](docs/architecture/package-management.md). These are target designs, not yet implemented features.

See the [Rust-first implementation and low-memory performance policy](docs/architecture/rust-first-performance.md) for language boundaries, migration sequencing, RAM targets, and evidence required for performance claims.

## Bootloader and recovery architecture

StarstruckOS is developing a first-party modular bootloader with a native x86-64 UEFI path, validated ELF64 loading, a versioned kernel handoff ABI, memory-map handling, and a separately maintained legacy BIOS path.

The UEFI path has progressed beyond an EFI application-only demo: it includes a boot menu, configuration parsing, kernel staging, ExitBootServices handling, and kernel handoff paths exercised under OVMF. This is an emulator-validated foundation, not a claim of broad physical-hardware compatibility.

**Fyxa Sentinel** is the planned independent recovery subsystem. Its architecture and validation contracts are in development; an independently bootable recovery image and autonomous repair engine are not yet available. Recovery must remain deterministic and usable without AI, while any AI-assisted repair stays outside ring 0 and requires explicit authorization.

See the [bootloader architecture](docs/architecture/bootloader.md), [boot information ABI](boot/include/boot_info.h), [Fyxa Sentinel recovery architecture](docs/architecture/fyxa-sentinel.md), and [Fyxa integration plan](docs/architecture/fyxa.md).

## Current bootstrap targets

### Legacy BIOS

The legacy path is an experimental 16/32-bit bootstrap with a 512-byte boot sector, second stage, A20/GDT setup, protected-mode entry, a freestanding kernel, VGA output, and COM1 diagnostics. It is retained as a compatibility and development path, not the primary architecture.

```sh
make
make run
make test
```

### UEFI

The primary development path is x86-64 UEFI. The current implementation includes the EFI boot application, bounded configuration parsing, boot selection, ELF64 kernel loading/staging, memory-map handling, ExitBootServices, and kernel handoff. The OVMF test suite also exercises disposable QEMU storage devices; it must never touch a host physical disk.

```sh
sudo apt install -y gnu-efi gcc make qemu-system-x86 ovmf dosfstools mtools fdisk e2fsprogs exfatprogs
make uefi-app
make test-uefi
```

To try the desktop yourself, run `make run-uefi`. It also attaches a disk for saved work, `starstruck-user-data.img` (made the first time and kept after that), so the folders, files, Notepad notes and Settings choices you make are still there the next time you run it. Delete that file to start fresh.

These tests establish behavior in the configured emulator environment only. They do not establish compatibility with every UEFI implementation, motherboard, storage controller, GPU, or physical machine.

## Current technical boundaries

- **Kernel and memory:** x86-64 kernel foundations include physical and virtual memory management, address spaces, heap and stack support, interrupt/exception infrastructure, and frame metadata. These components remain under active hardening and emulator testing.
- **Execution:** task/context runtime and a cooperative single-CPU scheduler are present. This is not preemptive or SMP multitasking, and the user-process path is not yet a complete general-purpose application runtime.
- **Storage:** a bounded RAM VFS remains available. Rust storage components and QEMU virtio-blk integration exercise partition parsing and filesystem reads against disposable images; controlled FAT16/FAT32 writes are also tested through QEMU with flush and reboot-persistence checks. ext2 writes have host-side crash tests but are not yet integrated into the QEMU boot path. This is not a production storage stack or a guarantee of physical-device support.
- **Desktop:** the software framebuffer renderer, compositor/window-management foundations, and built-in desktop applications are under development. There is no production GPU driver stack.
- **Networking:** the built-in Browser is an offline shell; a complete network stack and internet-capable browser are not available yet.
- **Rust migration:** new subsystems are Rust-first, but the kernel remains mixed C, Rust, and assembly. Existing C code is migrated incrementally behind tested interfaces.
- **Recovery:** boot-state, update-slot, crash-record, and recovery-validation components provide tested foundations. Persistent boot-health policy and an independently bootable Fyxa Sentinel recovery environment remain unfinished.
- **Audio:** source-based system sound assets and staging tools are available. A complete integrated desktop audio service and production hardware support remain future work.
- **Hardware support:** OVMF/QEMU results are not physical-hardware certification. Do not install this experimental OS on a physical machine or use it as a daily driver.

## Roadmap

For verified subsystem status, prioritized milestones, implementation progress, and acceptance criteria, see the [detailed development roadmap](docs/ROADMAP.md). The roadmap distinguishes implemented code, emulator-tested behavior, and future design; it is the authoritative status ledger.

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

