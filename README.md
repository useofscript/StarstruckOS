# StarstruckOS

**StarstruckOS** is an independent x86-64 operating-system project built from the boot path upward. Its direction is Rust-first, UEFI-first, privacy-first and performance-measured, with a native desktop and a permissioned integration for Fyxa AI.

**Repository status reviewed:** December 16, 2026. This is an experimental development OS, not a daily-driver system. Do not install it on physical disks or rely on it for production data.

## Project principles

- **Privacy by default:** no mandatory account, telemetry, cloud AI, advertising identifiers or hidden data collection. Local operation is the baseline.
- **Performance with evidence:** keep memory and boot costs measurable; do not claim to be the fastest OS without reproducible comparisons.
- **Rust-first, not rewrite-at-all-costs:** new kernel subsystems should prefer no_std Rust. Keep assembly for CPU entry/context switching and narrow C boundaries where migration is not yet justified.
- **User control:** Fyxa may diagnose and recommend. Hardware tuning, firmware changes, destructive repairs and privileged actions require deterministic policy and explicit authorization.
- **AI stays out of ring 0:** Fyxa runs in isolated user space or a separately booted Sentinel recovery environment. The OS must function without AI.
- **Safe development:** QEMU disposable disks only; never test against a host physical disk.

## Current implementation snapshot

This is a summary of tested development foundations, not a claim of production readiness.

- **Boot:** x86-64 UEFI loader with configuration parsing, ELF loading/handoff work and OVMF tests. The legacy BIOS path is experimental.
- **Kernel:** PMM/VMM, address-space and heap foundations, interrupt/exception handling, task/context runtime, a cooperative single-CPU scheduler and ring-3 smoke tests. The kernel remains mixed C/Rust.
- **Processes and IPC:** per-process handle tables, close/duplicate system calls, bounded message channels and a QEMU smoke test where two user programs exchange messages. No preemptive scheduler or SMP yet.
- **Storage:** QEMU virtio-blk read/write/flush, MBR/GPT parsing, FAT/ext2/exFAT/NTFS readers and crash-conscious FAT16/32 write operations. A FAT write survives a QEMU reboot. ext2 mutation code has host/crash tests; QEMU write-and-reboot integration remains unfinished. The desktop's general VFS is not yet fully backed by persistent volumes.
- **Display and desktop:** GOP/software rendering, back buffer and partial redraws, plus a QEMU virtio-gpu 2D path that displays the desktop. The glass-style shell includes a Start menu, taskbar, Settings, Task Manager, File Explorer, Notepad and Calculator.
- **Drivers and audio:** Rust PS/2 keyboard/mouse and PIC/PIT components; QEMU Intel HD Audio discovery, test playback, volume/mute, virtual surround and output restart. These are not physical-hardware support claims.
- **Security:** UEFI boot-manifest signature/hash verification, signed update-bundle validation, A/B update-state logic, first-boot policy and Fyxa permission-rule foundations. End-to-end protected update/rollback and Sentinel recovery are not complete.
- **WRAITH:** Rust library foundations for definitions, hashing, pattern matching, launch decisions and quarantine records. The isolated running service and protected quarantine integration are not complete.
- **Not implemented:** a complete network stack, production user-space service manager, preemptive/SMP scheduling, physical GPU driver support, full audio service, independent Sentinel recovery image, production installer and Windows .exe compatibility.

## Build and test

Build dependencies and exact commands are maintained in the Makefile and workflow files. Common development checks include:

```sh
make
make test
make test-uefi
make test-perf-budget
make test-audio
```

Run the commands supported by the checked-out revision; inspect make help or the Makefile if a target differs. The current CI includes Rust kernel, build/boot, UEFI, bootloader contract, low-end performance budget and audio validation workflows.

## Roadmap and architecture

- [Complete development roadmap](docs/ROADMAP.md)
- [Architecture documentation](docs/architecture/)
- [Security documentation](docs/security/)
- [Audio integration](docs/AUDIO.md)

The roadmap distinguishes implemented, host-tested, QEMU-tested, physical-hardware-tested and planned work. Emulator success does not establish physical hardware compatibility.

## Current next milestones

1. Finish ext2 write integration and reboot persistence on disposable QEMU media.
2. Integrate persistent volumes through a safe VFS mount policy.
3. Complete general process launch, handle transfer, waits and lifecycle management.
4. Build credentials, authenticated IPC, a default-deny privileged broker and service manager.
5. Implement networking and a unified input event contract.
6. Integrate secure update state with protected storage, health confirmation and independent Sentinel recovery.
7. Turn WRAITH's tested library into a constrained isolated service.
8. Replace desktop placeholder data with real service-backed state.

See docs/ROADMAP.md for dependencies and acceptance criteria.

## Contribution rules

- Branch from the latest main; do not commit directly to it.
- Keep PRs focused and independently testable.
- Run relevant host tests and QEMU/OVMF checks.
- Merge only after required CI checks pass and conflicts are resolved.
- Do not claim a feature is complete because its interface or design document exists.
- Never use a host physical disk, firmware setting, voltage, clock or other irreversible host state in automated tests.
