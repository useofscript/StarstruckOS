# StarstruckOS

**StarstruckOS** is an independent operating-system project built from the boot path upward. The long-term goal is a self-hosted, performance-first desktop OS with its own kernel, system services, application model, and a permissioned native integration for Fyxa AI.

## Performance objective

Performance is a core architectural requirement. StarstruckOS will prioritize native execution, low latency, multicore scalability, efficient memory and I/O, hardware-accelerated graphics, and a minimal background service footprint. Every performance claim must be backed by repeatable benchmarks. See [the performance engineering policy](docs/architecture/performance.md).

## Bootloader and recovery architecture

StarstruckOS is developing a first-party modular bootloader. The target architecture uses a native x86-64 UEFI entry path, a shared boot core, a versioned kernel handoff ABI, validated ELF64 kernel loading, and a separately maintained legacy BIOS compatibility path.

**Fyxa Sentinel** is the planned independent recovery subsystem. It is designed to boot separately from a failed primary kernel, diagnose boot failures and crashes, and perform bounded, verifiable repairs with rollback protection. Its CPU inference path is the baseline; GPU acceleration is optional. A minimal RAM-resident recovery mode and deterministic diagnostics remain available when AI inference cannot run.

See the [bootloader architecture](docs/architecture/bootloader.md), [boot information ABI](boot/include/boot_info.h), and [Fyxa Sentinel recovery architecture](docs/architecture/fyxa-sentinel.md).

The current BIOS implementation remains an experimental 16-bit/32-bit bootstrap. It is not yet a universal or production-ready bootloader. Sentinel is an architecture and ABI design at this stage, not a functioning recovery environment.

## Current bootstrap milestone: BIOS boot and kernel diagnostics

The initial implementation targets x86 PCs using legacy BIOS and QEMU:

1. A 512-byte first-stage boot sector uses BIOS INT 13h extensions to load stage two.
2. A custom second-stage loader reads the kernel from disk, enables A20, installs a GDT, and enters 32-bit protected mode.
3. A tiny assembly entry point establishes a known stack and calls the freestanding C kernel.
4. The kernel writes directly to VGA text memory and initializes COM1 serial output for diagnostics.
5. The boot stages explicitly clear the CPU direction flag before using string instructions.

This is a deliberately small bootstrap experiment. It does not yet implement UEFI, x86-64 long mode, a filesystem, paging, interrupts, drivers, user mode, or multitasking. It is not suitable for installation on real hardware.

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

To run the automated BIOS boot smoke test:

```bash
make test
```

The test boots the image in QEMU, captures COM1 output, and checks for kernel startup messages. The disk image is created at `build/starstruckos.img`. QEMU runs it as a virtual disk; no physical disk is modified.

The bootloader contract tests can be run with:

```bash
make test-boot-abi
make test-boot-state
make test-crash-record
make test-recovery-validate
```

GitHub Actions runs the BIOS build and boot smoke test, along with the bootloader contract tests, on their configured workflows.

## Current technical boundaries

- The implemented boot path is an experimental legacy BIOS loader; the native x86-64 UEFI path is an architectural target, not yet implemented.
- The existing BIOS kernel enters 32-bit protected mode; x86-64 long mode is not implemented yet.
- The BIOS bootstrap uses a fixed disk layout and fixed-size kernel load.
- The repository includes tested boot-state, crash-record, and recovery-handoff validation contracts. It does not yet include persistent boot-state storage, a panic handler, an executable recovery kernel, or autonomous repair execution.
- No paging, IDT, exception handlers, hardware interrupts, drivers, filesystem, user mode, or multitasking are implemented in the current BIOS kernel.
- This is experimental educational software, not suitable for production or installation on a real machine.

See [the system overview](docs/architecture/overview.md), [bootloader architecture](docs/architecture/bootloader.md), [Fyxa integration plan](docs/architecture/fyxa.md), and [Fyxa Sentinel recovery architecture](docs/architecture/fyxa-sentinel.md).

## Roadmap

- [x] Define a from-scratch BIOS boot chain and freestanding kernel scaffold.
- [x] Add COM1 serial diagnostics and a QEMU boot smoke-test workflow.
- [x] Define and test the versioned boot information ABI.
- [x] Add validation contracts for boot state, crash records, and recovery handoff metadata.
- [ ] Verify the BIOS boot image through the hosted CI runner and inspect the serial log.
- [ ] Implement the x86-64 UEFI loader and ELF64 kernel handoff.
- [ ] Implement persistent boot-state storage, boot-attempt tracking, health confirmation, and known-good boot selection.
- [ ] Add an IDT, CPU exception handlers, and a panic/crash capture path.
- [ ] Implement physical and virtual memory management.
- [ ] Add timer, keyboard, storage, and other essential drivers.
- [ ] Build a shell and basic user-mode execution.
- [ ] Design and implement a filesystem.
- [ ] Add process scheduling, IPC, and networking.
- [ ] Build the independent Fyxa Sentinel recovery image and deterministic diagnostics.
- [ ] Add crash handoff, transactional repair execution, rollback, and protected recovery storage.
- [ ] Integrate Fyxa CPU inference with optional GPU acceleration in recovery user space.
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
