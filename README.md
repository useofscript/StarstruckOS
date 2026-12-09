# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Bootloader direction

StarstruckOS is developing a first-party modular bootloader. The target architecture uses a native x86-64 UEFI entry path, a shared boot core, a versioned kernel handoff ABI, validated ELF64 kernel loading, clear recovery behavior, and a separately maintained legacy BIOS compatibility path.

The current BIOS implementation remains an experimental 16-bit/32-bit bootstrap. It is not yet a universal or production-ready bootloader. See the [bootloader architecture](docs/architecture/bootloader.md) and [boot information ABI](boot/include/boot_info.h).

## Performance objective

Performance is a core architectural requirement. StarstruckOS will prioritize native execution, low latency, multicore scalability, efficient memory and I/O, hardware-accelerated graphics, and a minimal background service footprint. Every performance claim must be backed by repeatable benchmarks. See the [performance engineering policy](docs/architecture/performance.md).

## Current bootstrap milestone

The initial implementation targets x86 PCs using legacy BIOS and QEMU:

1. A 512-byte first-stage boot sector uses BIOS INT 13h extensions to load stage two.
2. A custom second-stage loader reads the kernel from disk, enables A20, installs a GDT, and enters 32-bit protected mode.
3. A tiny assembly entry point establishes a known stack and calls the freestanding C kernel.
4. The kernel writes directly to VGA text memory.

This is a deliberately small experiment. It does not yet implement UEFI, x86-64 long mode, a filesystem, paging, interrupts, drivers, user mode, or multitasking. It is not suitable for installation on real hardware.

## Build on Windows

Use WSL2 with Ubuntu, then install NASM, Make, GCC, GNU binutils, and QEMU:

    sudo apt update
    sudo apt install -y nasm make gcc binutils qemu-system-x86

From the repository root:

    make
    make run

The disk image is created at build/starstruckos.img. QEMU runs it as a virtual disk; no physical disk is modified.

## Roadmap

- [x] Define a from-scratch BIOS boot chain and freestanding kernel scaffold.
- [ ] Build and verify the first BIOS boot in QEMU.
- [ ] Add serial diagnostics and a panic path.
- [ ] Implement the IDT, CPU exception handlers, and PIC/APIC support.
- [ ] Discover the BIOS memory map and implement physical memory allocation.
- [ ] Add paging and a kernel heap.
- [ ] Add timer and keyboard drivers.
- [ ] Build a shell and basic user-mode execution.
- [ ] Design and implement a filesystem.
- [ ] Add process scheduling, IPC, and networking.
- [ ] Implement the x86-64 UEFI loader and ELF64 kernel handoff.
- [ ] Add the boot menu, configuration, recovery, and diagnostics.
- [ ] Maintain a legacy BIOS compatibility adapter where practical.
- [ ] Build the graphical shell and application framework.
- [ ] Integrate Fyxa through a permissioned user-space system service.
- [ ] Establish reproducible performance baselines for every major subsystem.

## Project principles

- Keep the kernel small and privileged code minimal.
- Design for measurable performance, not speculative micro-optimization.
- Preserve a safe portable baseline and gate CPU-specific optimizations by detected features.
- Do not put AI inference or policy decisions inside the kernel.
- Make privileged operations explicit, auditable, and permission-checked.
- Develop in small milestones that can be tested in an emulator.
- Never test experimental boot code against the host's physical disk.
