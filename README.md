# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted, performance-first desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Performance objective

Performance is a core architectural requirement. StarstruckOS will prioritize native execution, low latency, multicore scalability, efficient memory and I/O, hardware-accelerated graphics, and a minimal background service footprint. Every performance claim must be backed by repeatable benchmarks. See [the performance engineering policy](docs/architecture/performance.md).

## Bootloader and recovery architecture

StarstruckOS is developing a first-party modular bootloader. The target architecture uses a native x86-64 UEFI entry path, a shared boot core, a versioned kernel handoff ABI, validated ELF64 kernel loading, and a separately maintained legacy BIOS compatibility path.

**Fyxa Sentinel** is the planned independent recovery subsystem. It is designed to boot separately from a failed primary kernel, diagnose boot failures and crashes, and perform bounded, verifiable repairs with rollback protection. Its CPU inference path is the baseline; GPU acceleration is optional. A minimal RAM-resident recovery mode and deterministic diagnostics remain available when AI inference cannot run.

See the [bootloader architecture](docs/architecture/bootloader.md), [boot information ABI](boot/include/boot_info.h), [Fyxa Sentinel recovery architecture](docs/architecture/fyxa-sentinel.md), and [performance engineering policy](docs/architecture/performance.md).

The current BIOS implementation remains an experimental 16-bit/32-bit bootstrap. It is not yet a universal or production-ready bootloader. Sentinel is an architecture and ABI design at this stage, not a functioning recovery environment.

## Current bootstrap milestone

The initial implementation targets x86 PCs using legacy BIOS and QEMU:

1. A 512-byte first-stage boot sector uses BIOS INT 13h extensions to load stage two.
2. A custom second-stage loader reads the kernel from disk, enables A20, installs a GDT, and enters 32-bit protected mode.
3. A tiny assembly entry point establishes a known stack and calls the freestanding C kernel.
4. The kernel writes directly to VGA text memory and initializes COM1 serial output for diagnostics.
5. The boot stages explicitly clear the CPU direction flag before using string instructions.

This is a deliberately small experiment. It does not yet implement UEFI, x86-64 long mode, a filesystem, paging, interrupts, drivers, user mode, or multitasking. It is not suitable for installation on real hardware.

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

To run the automated build and boot smoke tests:

```bash
make test
```

The boot smoke test runs the image in QEMU, captures COM1 output, and checks for kernel startup messages. The image is created at `build/starstruckos.img`; QEMU uses it as a virtual disk, so no physical disk is modified. The test target also runs the boot ABI, boot-state, crash-record, and recovery-validation contract tests.

## Current technical boundaries

- Legacy BIOS boot only; the native UEFI loader is not implemented yet.
- 32-bit protected mode; x86-64 long mode is not implemented yet.
- Fixed disk layout and fixed-size kernel load for the bootstrap milestone.
- No paging, IDT, exception handlers, hardware interrupts, drivers, filesystem, user mode, or multitasking yet.
- The boot-state and crash/recovery components currently validate data contracts; they do not yet implement persistent storage, a panic handler, or an executable recovery environment.
- This is experimental educational software, not suitable for production or installation on a real machine.

See [docs/architecture/overview.md](docs/architecture/overview.md) for the original kernel architecture, [docs/architecture/bootloader.md](docs/architecture/bootloader.md) for the bootloader design, and [docs/architecture/fyxa.md](docs/architecture/fyxa.md) for the Fyxa integration plan.

## Roadmap

- [x] Define a from-scratch BIOS boot chain and freestanding kernel scaffold.
- [x] Add COM1 serial diagnostics and a QEMU boot smoke-test workflow.
- [ ] Verify the BIOS boot image on the hosted CI runner and inspect the serial log.
- [ ] Add an IDT, CPU exception handlers, and a panic path.
- [ ] Discover the BIOS memory map and implement physical memory allocation.
- [ ] Add paging and a kernel heap.
- [ ] Add timer and keyboard drivers.
- [ ] Build a shell and basic user-mode execution.
- [ ] Design and implement a filesystem.
- [ ] Add process scheduling, IPC, and networking.
- [ ] Implement the x86-64 UEFI loader and ELF64 kernel handoff.
- [ ] Implement boot-state persistence, boot-attempt tracking, health confirmation, and a known-good boot entry.
- [ ] Build the independent Fyxa Sentinel recovery image and deterministic diagnostics.
- [ ] Add crash capture, recovery handoff, transactional repairs, rollback, and protected recovery storage.
- [ ] Integrate Fyxa CPU inference with optional GPU acceleration in recovery user space.
- [ ] Maintain a legacy BIOS compatibility adapter where practical.
- [ ] Build the graphical shell and application framework.
- [ ] Establish reproducible performance baselines for every major subsystem.

## Project principles

- Keep the kernel small and privileged code minimal.
- Design for measurable performance, not speculative micro-optimization.
- Preserve a safe portable baseline and gate CPU-specific optimizations by detected features.
- Do not put AI inference or policy decisions inside the kernel.
- Let AI propose typed repair plans; deterministic policy and repair code authorize and execute them.
- Make privileged operations explicit, auditable, transactional, and permission-checked.
- Preserve a verified recovery path and never overwrite the last known-good image during an update.
- Develop in small milestones that can be tested in an emulator.
- Never test experimental boot code against the host's physical disk.
