# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted, performance-first desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Performance objective

Performance is a core architectural requirement. StarstruckOS will prioritize native execution, low latency, multicore scalability, efficient memory and I/O, hardware-accelerated graphics, and a minimal background service footprint. Every performance claim must be backed by repeatable benchmarks. See [the performance engineering policy](docs/architecture/performance.md).

## Current milestone: BIOS boot and kernel diagnostics

The initial implementation targets x86 PCs using legacy BIOS and QEMU:

1. A 512-byte first-stage boot sector uses BIOS INT 13h extensions to load stage two.
2. A custom second-stage loader reads the kernel from disk, enables A20, installs a GDT, and enters 32-bit protected mode.
3. A tiny assembly entry point establishes a known stack and calls the freestanding C kernel.
4. The kernel writes directly to VGA text memory and initializes COM1 serial output for diagnostics.
5. The boot stages explicitly clear the CPU direction flag before using string instructions.

This is deliberately a small first milestone. It does not use GRUB or another OS kernel. It does use standard development tools (NASM, GCC, GNU binutils, Make, and QEMU). The 32-bit BIOS path is a bootstrap target, not the final architecture.

## Build on Windows

Use WSL2 with Ubuntu, then install:

```bash
sudo apt update
sudo apt install -y nasm make gcc binutils qemu-system-x86
```

From the repository root:

```bash
make
make run
```

To run the automated boot smoke test:

```bash
make test
```

The test boots the image in QEMU, captures COM1 output, and checks for kernel startup messages. The disk image is created at `build/starstruckos.img`. QEMU runs it as a virtual disk; no physical disk is modified.

GitHub Actions runs the same build and boot smoke test for pushes to the development branches and pull requests targeting `main`.

## Current technical boundaries

- Legacy BIOS boot only; UEFI is a future milestone.
- 32-bit protected mode; x86-64 long mode is not implemented yet.
- Fixed disk layout and fixed-size kernel load for the bootstrap milestone.
- No paging, IDT, exception handlers, hardware interrupts, drivers, filesystem, user mode, or multitasking yet.
- This is experimental educational software, not suitable for production or installation on a real machine.

See [docs/architecture/overview.md](docs/architecture/overview.md) for the architecture and [docs/architecture/fyxa.md](docs/architecture/fyxa.md) for the planned AI integration.

## Roadmap

- [x] Define a from-scratch BIOS boot chain and freestanding kernel scaffold.
- [x] Add COM1 serial diagnostics and a QEMU boot smoke-test workflow.
- [ ] Verify the boot image on the hosted CI runner and inspect the serial log.
- [ ] Add an IDT, CPU exception handlers, and a panic path.
- [ ] Discover the BIOS memory map and implement physical memory allocation.
- [ ] Add paging and a kernel heap.
- [ ] Add timer and keyboard drivers.
- [ ] Build a shell and basic user-mode execution.
- [ ] Design and implement a filesystem.
- [ ] Add process scheduling, IPC, and networking.
- [ ] Transition to x86-64 and add an independently implemented UEFI boot path.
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
