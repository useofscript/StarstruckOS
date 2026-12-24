# StarstruckOS Roadmap

**Status reviewed:** 2026-12-21  
**Default branch:** `main`  
**Direction:** Rust-first, x86-64, UEFI-first, privacy-first, low-memory, performance-measured.

This roadmap is an implementation plan, not a claim that every listed subsystem is production-ready. Status is based on the repository's current source, build targets, tests, and architecture contracts. Emulator smoke tests do not establish hardware compatibility or release readiness.

## Vision

StarstruckOS aims to be the best operating system for Windows and Linux users who want an easy, familiar interface, use as little RAM as possible, and get the most performance out of their hardware.

- **Easy to use:** a simple desktop that people coming from Windows or Linux can pick up without relearning everything, with Windows program support as a long-term goal (P7).
- **Light on memory:** the system itself should leave as much RAM as possible for the user's own programs.
- **Fast:** get the best possible performance from the user's system, proven with published, repeatable measurements (rule 3 and P6), not claimed in advance.
- **Private:** user data is never sold, no account is required, and nothing about the user leaves the device unless they choose to share it (see `docs/architecture/privacy.md`).
- **Secure:** isolation, least privilege and safe recovery are built in from the start.

These are goals that guide every decision in this roadmap. They do not describe what the OS can do today; section 1 does that.

## Performance budget (low-end reference machine)

To keep "light on memory" and "fast" honest, every change is measured on a low-end reference machine: a QEMU stand-in for a Celeron-class PC with 2 cores of an Intel Atom (Goldmont, "Denverton") CPU model that has no AVX, and 2 GiB of RAM. `make test-perf-budget` boots it and fails CI when a budget is exceeded. Design, method and limits: `docs/architecture/performance-budget.md`. Numbers and machine: `scripts/perf-budget.json`.

| Measure (at first idle) | Baseline, Dec 14, 2026 | Budget |
|---|---|---|
| RAM held by the kernel (image, stack, frame metadata, allocated pages) | 7,016 KiB | 7,552 KiB |
| Installed RAM not free for programs (kernel plus firmware and loader memory still in use; boot-services memory is reclaimed) | 14,176 KiB | 16,384 KiB |
| Kernel boot, kernel entry to idle | 1,054 ms | 1,100 ms |
| Total boot, machine reset to idle (includes a 1 s boot menu) | 3,218 ms | 3,500 ms |

Times are virtual time under QEMU `-icount` (one instruction per nanosecond), so they repeat exactly on any host but are not real Celeron timings. A budget may be raised only in the same PR that explains why in the design note.

## 1. Verified baseline

The current repository has advanced beyond the original BIOS bootstrap:

| Subsystem | Verified repository state | Remaining boundary |
|---|---|---|
| Legacy BIOS | 16/32-bit experimental boot path and QEMU smoke test | Compatibility/demo path; not the primary architecture |
| UEFI | x86-64 EFI application, configuration parsing, ELF staging, boot menu, memory-map handling, ExitBootServices and kernel handoff paths | OVMF-tested foundation; hardware and firmware matrix still required |
| Kernel memory | PMM, VMM, address-space, heap, stack and frame-metadata components with host/runtime tests | Hardening, stress tests, fragmentation and pressure behavior |
| Interrupts | IDT/ISR, exception diagnostics, TSS and interrupt tests | Complete fault policy, driver IRQ coverage and broader adversarial testing |
| Execution | Task/context runtime, single-CPU scheduler, private address-space switching; the timer pauses user programs after a 10-20 ms slice | Kernel tasks stay cooperative; no SMP or priorities |
| User execution | User-process preparation, ring-3 entry/IRETQ and syscall smoke-test targets exist | Not a complete general-purpose process, credential, or application runtime |
| Graphics | GOP framebuffer handoff, software renderer, desktop/window-management components | No GPU acceleration, full display-driver stack or production compositor |
| Built-in applications | Terminal, Explorer, local Browser shell and App Store catalog/launch actions | Browser has no internet networking; package installation is not implemented |
| Filesystem | Bounded RAM VFS, saved to a user data disk when one is attached (QEMU) | The VFS stays small (64 items, 256-byte files); saved work needs a disk marked for user data, QEMU only |
| Rust | Pinned toolchain, `no_std` kernel crate, Rust task/runtime/context and extended-state components linked into the kernel build | Kernel remains mixed C/Rust; migration is incremental |
| Fyxa Sentinel | Recovery architecture and validation contracts | No independently bootable recovery image or autonomous repair engine |
| Audio | Reproducible source-based system sound assets and staging scripts | No kernel audio driver or integrated sound server/session manager |

The README's older technical-boundaries and roadmap sections do not fully reflect the current source tree. Keep this document as the detailed status ledger and update the README whenever a milestone changes what users can actually run.

## 2. Non-negotiable engineering rules

1. **Rust by default for new subsystems.** Use `no_std` Rust for kernel policy, memory/storage abstractions, process services, and native utilities. Keep assembly for exact CPU entry/context-switch instructions and retain C only at narrow, tested compatibility boundaries.
2. **No mass rewrite.** Migrate one subsystem at a time. Preserve the C ABI until the Rust implementation passes equivalent host tests and QEMU/OVMF tests.
3. **No unsupported speed claims.** Describe the project as Rust-first, lightweight and performance-focused. Do not claim it is the fastest OS until repeatable comparisons support that claim.
4. **Measure memory honestly.** Keep 4 GiB as a practical full-desktop target and 8 GiB as a comfortable baseline, not a claim that more RAM is useless. Report kernel, process, graphics and reclaimable-cache use separately.
5. **Keep Fyxa out of ring 0.** AI is optional user-space/recovery functionality, resource-limited and permission-controlled. Deterministic code validates and executes any approved operation.
6. **Protect the known-good boot path.** Never test against a host physical disk. Use disposable QEMU images, bounded parsers, rollback, and failure-injection tests.
7. **Small, mergeable PRs.** Branch from current `main`, keep one cohesive objective per PR, and merge only after conflict checks and required CI pass.

## 3. Priority order

### P0 — Build and test reliability

- Make the pinned Rust toolchain checks explicit in CI: formatting, host-side unit tests where supported, and the freestanding `x86_64-unknown-none` build.
- Ensure the PR workflow tests the exact PR head SHA, not a mutable branch name, and reports checkout failures distinctly from compiler/test failures.
- Keep the complete `make test` and OVMF smoke test as required gates for kernel/boot changes.
- Add a documented local one-command validation path and record the exact toolchain versions.

**Exit criteria:** a clean PR checkout reproducibly builds the BIOS image, Rust kernel archive, UEFI application/kernel test image, and passes all host and emulator checks.

### P1 — Persistent storage foundation (next subsystem)

The RAM-only VFS is the largest immediate blocker for a usable OS: files disappear at reboot, the node/content limits are tiny, and package installation, user settings, logs and recovery records have nowhere durable to live.

1. Define a Rust-first block-device contract with fixed logical-block size, capacity, checked LBA ranges, bounded buffers, and explicit I/O errors.
2. Add host tests for range overflow, zero-length requests, unaligned buffers, device-capacity boundaries, and short/error transfers.
3. Add a QEMU-only virtual block device backend and disposable disk-image test harness. Do not bind it to a host disk.
   - Progress: read-only virtio PCI discovery (`rust/kernel/src/virtio`) identifies virtio functions, decodes BARs without sizing them, and parses the modern capability list with bounded, host-tested validation. The transport layer (`virtio/transport.rs`) runs the reset, status and feature handshake up to FEATURES_OK through an abstract register interface, with bounded polling and host tests against a simulated device. `virtio/queue.rs` manages a bounded split virtqueue (power-of-two size up to 256, chains up to 16 buffers) and validates every completion the device reports. The UEFI boot test (`make test-uefi`) now attaches a disposable, read-only 1 MiB QEMU virtio-blk disk, and the kernel runs a read-only PCI scan at boot that finds it through the Rust probe. The scan itself reads configuration space only. After the scan, `virtio/blk.rs` performs the first DMA read: the kernel maps the device's register windows uncached (`starstruck_vmm_map_mmio_page`, which refuses PMM-managed RAM), allocates two DMA pages, turns on bus mastering for that one device with legacy interrupts masked, and the Rust driver negotiates features, programs one polled queue, sets DRIVER_OK, reads sector 0 and resets the device before the kernel restores the PCI command register and frees the pages. Every wait is bounded, and the boot test checks the scratch disk's signature. The boot test also attaches a second, writable 1 MiB scratch image, created fresh on every run. The driver can now write sectors (`VirtioBlk::write_sector`), but refuses whenever the device offers VIRTIO_BLK_F_RO, and the kernel only writes through `scratch_write_check`: it writes nothing unless sector 0 starts with the writable scratch signature, never writes sector 0, writes a fixed pattern to one sector (now sector 40, between the GPT and the first partition), reads it back and compares. After QEMU exits, the test checks on the host that the pattern reached the writable image and that the read-only image is unchanged. This is verified under QEMU only, not on physical hardware. The driver negotiates VIRTIO_BLK_F_FLUSH and sends flush requests; the scratch write check refuses a disk that cannot flush and flushes after each write before reading it back. A second QEMU run in `make test-uefi` checks the refusals at boot: a disk with the writable signature attached read-only is refused as read-only, a writable disk without the signature is only read, and the host confirms neither image changed. `VirtioBlockDevice` now connects the driver to the Rust block-device layer (`storage::block::BlockDevice`): the block layer validates every transfer first, the adapter runs it one sector at a time, and any device failure halts it until the device is set up again. At boot the scratch check also writes and verifies the next two sectors through this layer, and the host checks the image afterwards. `storage/partition.rs` now parses MBR and GPT partition tables read-only through that layer, with host tests for malformed, truncated, overlapping and out-of-range tables (see `docs/architecture/storage.md`, Phase C). At boot the kernel now reads the read-only scratch disk's partition table through this layer: `make test-uefi` gives that disk a GPT made by `sfdisk` (now three partitions) and a marker in the first partition, the kernel reports both partitions and reads the marker through `PartitionDevice`, and the host checks the image's SHA-256 is unchanged afterwards. The scan also checks the backup GPT header and entry array at the end of the disk against the primary (`check_gpt_backup`) and reports a damaged or mismatched backup without repairing it; the boot test checks that the `sfdisk` backup verifies. QEMU only. Choosing and parsing the first read-only filesystem format inside a partition is the next step.
4. Select and document the first on-disk filesystem format only after the block contract and crash-consistency requirements are reviewed.
   - Decided Dec 14, 2026: read-only FAT (FAT12/16/32) first, then read-only ext2, behind one `storage::fs::FileSystem` interface. Writes wait for the crash-consistency work in item 5. Progress: the interface and the FAT reader are in `rust/kernel/src/storage` with host tests (see `docs/architecture/storage.md`, Phase C); the read-only ext2 reader is in `storage/ext2.rs` with host tests. A read-only exFAT reader (`storage/exfat.rs`) followed with host tests. A read-only NTFS reader (`storage/ntfs.rs`) for Windows drives followed, with host tests and a CI check against volumes made by ntfs-3g; it also reads very fragmented files and big directories whose attributes spill into other records (attribute lists), compressed (LZNT1) files, and symbolic links and junctions (followed only inside the volume); encrypted, cloud and "compact" files are listed and reported as such. A read-only ext4 reader (`storage/ext4.rs`, which also reads ext2 and ext3) for Linux drives followed, with host tests and a CI check against volumes made by e2fsprogs; it also reads volumes Linux did not unmount cleanly by replaying their journal in memory, without writing to the disk, lists and follows symbolic links, and reads small files and folders kept inside their inode. At boot the kernel reads one file each from a FAT12, an ext2, an exFAT, an NTFS and an ext4 partition on the QEMU scratch disk (QEMU only).
5. Implement mount/read/write/create/delete tests, metadata validation, and recovery from interrupted writes.
   - Design written Dec 14, 2026 (`docs/architecture/storage-write-safety.md`): shadow writes with one directory-entry sector as the commit point, flushes at each ordering point, a dirty bit, and crash-injection tests. FAT first, then ext2. Done so far: block-layer `flush`, virtio-blk flush support, the crash-test device, FAT16/FAT32 cluster allocation with the dirty bit and FSInfo handling, replacing an existing file's contents, creating files (8.3 and long names), deleting files, and creating and deleting empty folders (host-tested, also checked with `fsck.fat`). At boot in QEMU the kernel now writes one file to a FAT16 partition on the disposable writable scratch disk, and the host checks it with `fsck.fat` and `mtools` (QEMU only, not physical hardware). A second QEMU boot on the same disk reads the boot count the first boot wrote and writes it back one higher, so the write is shown to survive a reboot. New files can have long names, like `My Notes.txt`, with a short alias such as `MYNOTE~1.TXT` (checked with `fsck.fat` and `mdir`). ext2 writes have started: the clean/not-clean superblock state, block and inode allocation, creating, replacing and deleting files, and creating and deleting empty folders are host-tested (including crash tests) and cross-checked with `e2fsck` and `debugfs`. Writing to ext2 at boot in QEMU is next.
6. Keep the existing RAM VFS available as an early-boot and recovery fallback until persistent storage is reliable.

**Exit criteria:** QEMU can create a disposable disk image, boot StarstruckOS, write files, reboot, and read the same files back; corruption and interrupted-write tests fail safely without damaging unrelated sectors.

### P2 — Rust-first kernel migration

- Inventory each C subsystem, its callers, ABI, invariants, tests and hardware dependencies.
- Port leaf-level bounded parsers and pure policy logic first.
- Move storage metadata and filesystem validation into Rust before attempting driver or allocator rewrites.
- Add narrow typed FFI wrappers and document every unsafe invariant.
- Migrate one kernel subsystem per PR; retain the existing implementation until parity is demonstrated.
- Progress: task context, task manager, task runtime bookkeeping, guarded kernel stacks and virtual range allocation are in Rust behind the original C headers. Syscall decoding and `write` argument validation moved to `rust/kernel/src/syscall_args.rs` (Dec 14, 2026); the C dispatcher keeps the live-state checks and the user copy, and a C parity test checks the Rust constants against the C headers. The user-process launch fields are now private behind the lifecycle API in `user_process.h`, with a build check that keeps their layout header out of other kernel code (Dec 14, 2026). The frames behind the initial frame's code and stack pages are now pinned while a process is bound to a scheduler task (Dec 14, 2026). Next kernel-core candidate: the live dispatcher checks once the scheduler and process structures have Rust views.

**Exit criteria:** each migrated component has parity tests, documented FFI boundaries, no unexplained unsafe blocks, and passes the same QEMU runtime checks.

### P3 — Process and service foundation

- Complete ring-3 process lifecycle and syscall validation; distinguish smoke-test entry from supported process execution.
- Add kernel-enforced credentials, authenticated local IPC, handle ownership and resource limits.
- Add a deterministic service manager and per-service memory/CPU budgets.
- Keep the desktop and ordinary applications unprivileged.
- Implement the default-deny privileged broker before exposing administrative operations.
- Progress: a fixed-size, generation-checked per-process handle table with kinds and rights exists in Rust (`rust/kernel/src/handle_table.rs`, Dec 15, 2026); see `docs/architecture/handles.md`. Each user process can now own one table; destroy refuses while handles are open, and `starstruck_x64_user_process_reap` finishes an ended process in order (exit status, reap, close handles, destroy). The ring-3 boot smoke uses it with a real handle (Dec 15, 2026). Programs launched from ELF files get an empty table at launch (Dec 15, 2026). The `close` and `duplicate` system calls work through the table, and each handle holds one object reference (Dec 15, 2026). The first IPC object, a bounded message channel pool, exists in Rust with host tests (`docs/architecture/ipc-channels.md`, Dec 15, 2026). Programs can create channels and send and receive messages through handles (system calls 5 to 7), and `close`, `duplicate` and teardown manage channel references (Dec 15, 2026). The kernel can connect two programs with one channel before they start (each finds its end at the first handle), and the boot test runs two separate programs that talk through it (Dec 15, 2026). The kernel can start a program from an ELF image and move handles into it; child records use memory only while the child runs (`docs/architecture/program-spawn.md`, Dec 21, 2026). Programs can do the same with the `spawn` system call (number 8): a ring-3 program starts another from an ELF image in its memory, passes it a channel end and talks to it (Dec 21, 2026). `spawn` returns a process handle and `process_wait` (system call 9) gives the parent its child's exit status; child records are freed once the child is reaped and the last handle closed (Dec 21, 2026). The timer pauses a user program after a 10 to 20 ms slice, so a program that never yields cannot freeze the system (Dec 21, 2026). Programs keep running after startup: the bootstrap loop runs ready programs between desktop events and cleans up finished ones, and the kernel starts a first small program beside the desktop (Dec 21, 2026). `process_wait` sleeps until the child has ended, so a waiting parent uses no processor time (Dec 21, 2026). Channel receive sleeps until a message arrives or the other end closes (Dec 21, 2026). A parent can end a child through its process handle with `process_kill` (system call 10); the child ends with the killed status and is cleaned up as usual (Dec 21, 2026). Kernel hooks for Fyxa WRAITH (`docs/architecture/wraith-hooks.md`): the event and answer format, timed sleep, WRAITH registration, the program-start check with a 2-second limit, and pause / resume / end of programs are done (Dec 23-24, 2026); the rest waits on Storage and Security. Per-program limits (`docs/architecture/program-limits.md`): a program holds at most 4 whole channels and runs at most 2 children at once (Dec 24, 2026). Programs can ask for more memory with `memory_grow` (system call 12), up to 64 pages (256 KiB) each, and wait for a set time without using the processor with `sleep` (system call 13) (Dec 24, 2026). Service manager plan (`docs/architecture/service-manager.md`): processor time per program is counted, a program can be given a processor-time budget per second, and each program carries its own limits, which a parent can lower for its child but never raise (Dec 24, 2026); service declarations and the manager program follow.

**Exit criteria:** isolated unprivileged processes can launch, communicate through validated IPC, be terminated/reaped safely, and cannot access another process's memory or privileged operations.

### P4 — Drivers and networking

- Add a storage driver path suitable for QEMU first, then a documented hardware support matrix for NVMe and other devices.
- Implement a bounded network driver and TCP/IP/DNS/TLS stack in separately testable layers.
- Keep the local Browser explicit about offline/network capability until the full path is available.
- Add input, display and audio driver contracts without putting device policy in the kernel hot path unnecessarily.
  - Progress: the PS/2 keyboard queue and Set-1 decoder are ported to Rust (`rust/kernel/src/drivers/ps2_keyboard.rs`) behind the unchanged `keyboard.h` C ABI, and so are the i8042 controller and mouse probe (`drivers/ps2_controller.rs`), the mouse packet decoder (`drivers/ps2_mouse.rs`) and the pointer queue (`drivers/pointer.rs`), and the legacy PIC and PIT setup (`drivers/pic_pit.rs`). Next: one shared input-event contract.
- Add GPU drivers, ending with real Nvidia, AMD and Intel support. Design (Dec 15, 2026): `docs/architecture/gpu-drivers.md`. Order: a Rust display-driver interface with the GOP framebuffer as its first implementation; virtio-gpu 2D in QEMU; a native GPU memory and command interface; one open driver (Intel or AMD) through a Linux kernel interface shim; then Nvidia through its open kernel modules and GSP firmware. Nvidia's Windows kernel driver (WDDM) will not be loaded. The Nvidia app may later open under the Windows layer (P7), with its telemetry blocked by default, but its driver installs cannot work. Nothing here runs on real GPUs yet; QEMU only.
- Add a USB stack so USB keyboards and mice work on PCs without PS/2. Design: `docs/architecture/usb.md`. Order: xHCI discovery in the PCI scan (done Dec 21, 2026); controller start-up and finding devices on its ports (done Dec 21, 2026); HID boot keyboards and mice feeding the existing keyboard and pointer queues, with a QEMU check that a USB key press and mouse move arrive (done Dec 21, 2026); USB devices in the device list (done Dec 21, 2026). Hubs, hot-plug, USB storage and older controllers come later. QEMU only.
- Add audio drivers and an audio core under the Desktop's audio menu. Design: `docs/architecture/audio.md`. Steps: the audio engine in Rust (device list, default output and input, volume, mute, surround setting, driver details), the real backend for the Desktop's audio menu interface, behind `kernel/x86_64/audio_engine.h` (Dec 15, 2026); then an Intel HD Audio driver for QEMU (find it and start it, listing its outputs and inputs, and play a test tone in QEMU: done Dec 15, 2026); then volume applied to playback; StarstruckOS virtual surround for headphones, computed on the device with no measured data or licence ties; a driver management list (like Device Manager) with safe turn off/on; later microphone input and virtio-sound. Missing audio hardware never blocks boot.

**Exit criteria:** network and storage functionality is tested in QEMU with fault injection and does not compromise boot, isolation or low-memory behavior.

### P5 — Fyxa Sentinel and secure updates

- Build an independent, deterministic recovery environment before adding AI inference.
- Persist boot-attempt state and crash records with checksums and protected storage.
- Add known-good boot selection and transactional update/rollback.
- Add typed, allowlisted repair plans with preview, explicit authorization, audit records and rollback.
- Add CPU inference only as an optional user-space helper; GPU acceleration is optional, never a recovery dependency.
- Add first-boot setup: the screens that run once after installation to create the owner's local, anonymous account and record their choices, with every privacy, network and Fyxa-acting setting off by default and Fyxa's permissions granted by the owner. Design (Dec 14, 2026): `docs/security/FIRST_BOOT_SETUP.md`. Done: the defaults file `etc/starstruckos/setup-defaults.conf`, checked in `make test` so that no privacy, network or Fyxa-acting setting can default to on; and the setup-state record with its dual-slot selection and boot decision (`rust/kernel/src/setup_state.rs`, host-tested, not yet wired to storage); and Fyxa's permission rules with the executor's per-step check (`rust/kernel/src/fyxa_grants.rs`, host-tested); and the setup flow's screen order and Back/Next/Skip/Change/Finish rules (`rust/kernel/src/setup_flow.rs`, host-tested); and the name rules for user, display and computer names (`rust/kernel/src/account_names.rs`, host-tested). The pure-logic pieces are done; the working setup needs persistent storage (P1), credentials and the privileged broker (P3), and the desktop's screens.
- Add Fyxa WRAITH (Watchful Realtime Analysis and Integrity Threat Hunter), the built-in antivirus: launch checks for programs, local scans for known malware, quarantine and restore, all on the device with no cloud lookups. Definitions arrive inside signed update bundles. Design (Dec 15, 2026): `docs/security/WRAITH.md`. The pure-logic library comes first (`rust/wraith`); the service needs processes and the broker (P3), Storage's "from outside" mark and quarantine area (P1), and the desktop's Protection screen.

**Exit criteria:** simulated failed boots enter recovery, diagnostics work without a model, and repairs cannot modify protected/user data outside the authorized transaction.

### P6 — Desktop completion and performance validation

- Complete the native application/service model and persistent user settings.
- Build the built-in apps people expect from Windows and Linux: Settings (the control panel), Task Manager, File Explorer improvements, Updates and Security pages, then Notepad and Calculator. Each app is small (under 4 KiB of state, no heap), private (nothing leaves the machine; privacy settings start off) and a thin screen over the kernel's and the security work's own interfaces. Plan, app list and the kernel and security interfaces still missing: `docs/architecture/builtin-apps.md`.
- Add a production compositor/display path, robust text editing, and a network-capable browser only after the network stack is ready.
- Integrate the existing sound theme through a user-space audio service; missing audio hardware must not block boot. The audio core (mixer and surround) runs inside the kernel until processes and IPC exist (P3), then moves into this service with the same calls (`docs/architecture/audio.md`).
- Publish reproducible benchmarks for boot-to-interactive time, idle/loaded RAM, input latency, frame pacing, scheduler latency, syscalls, storage and power.
- Compare against named systems on equivalent hardware and publish scripts, build IDs, compiler versions, raw data, medians and tail distributions.

**Exit criteria:** a documented supported-hardware release can boot, persist data, run isolated applications, recover from interrupted updates, and publish independently reproducible performance results.

### P7 — Windows application compatibility (long term)

Goal: run ordinary Windows `.exe` programs as unprivileged applications next to native StarstruckOS apps. Nothing here is implemented; StarstruckOS cannot run any Windows program today. Design: `docs/architecture/windows-compat.md`.

- Direction (decided Dec 14, 2026): native support built into StarstruckOS, a Rust PE loader plus StarstruckOS's own NT/Win32 API layer, mostly in user space on top of native system calls. Wine or Proton on a Linux compatibility layer was considered and not chosen; the design note explains why.
- Stages: W1 PE parsing and validation in Rust with host tests; W2 a console `.exe` running in the QEMU boot test; W3 DLL loading, imports, C runtime and exception handling; W4 threads, waits, Windows file rules and a persistent registry; W5 GUI windows on the StarstruckOS desktop; W6 Direct3D through Vulkan (DXVK/VKD3D-Proton), audio and networking; W7 32-bit programs, installers and wider coverage.
- Depends on P1 persistent storage, P3 processes, threads, handles and IPC, P4 drivers and networking, and a GPU/Vulkan driver path that does not exist yet. Only W1 can start before those are ready, because it only parses files.
- This is a very large, multi-year area. Kernel-mode drivers, kernel anti-cheat and copy protection that inspects the OS are not planned.
- Licensing: Wine (LGPL-2.1-or-later) and ReactOS (mostly GPL-2.0) may be studied for API behaviour, but their code is not copied without a deliberate licence decision; leaked Microsoft source is never used.

**Exit criteria (first milestone, W2):** a MinGW-built 64-bit console program loaded from the QEMU disk prints its output and exits with its status code in the UEFI boot test, running as an unprivileged process.

### P8 — Server edition (long term)

Goal: a headless build of StarstruckOS for rack servers, starting with Dell PowerEdge R740 machines (two Xeon Scalable sockets, ECC RAM, iDRAC9), that runs network services such as the Guts & Bolts game servers as isolated services. Same kernel and base system as the desktop, built without the desktop; same vision (small, fast, private, secure). Nothing here is implemented; StarstruckOS cannot run server software today and has never booted on a server. Design: `docs/architecture/server-edition.md`.

- Direction (decided Dec 21, 2026): Linux software is rebuilt from source against a native POSIX layer (a musl-based C library and a C++ library on StarstruckOS system calls), not run through Linux binary emulation; services run in native sandboxes under a service manager, not Docker; the TCP/IP stack is layered `no_std` Rust; the first console is iDRAC Serial-over-LAN, then an SSH-compatible admin service that is off by default; updates reuse the signed A/B slots (P5).
- Missing today: more than one CPU (no APIC, SMP or preemption), NUMA, machine-check/ECC handling, any networking, a real serial driver (the kernel logs to QEMU's debug port only), USB input, a journaled filesystem, NVMe and RAID, threads, a POSIX API and a service manager.
- Stages: S1 headless boot in QEMU with a 16550 serial console, ACPI parsing and a server performance-budget machine; S2 SMP; S3 NUMA, large RAM and machine checks; S4 virtio-net and the TCP/IP stack; S5 journaled filesystem, NVMe and mirroring; S6 the POSIX layer, then Guts & Bolts' C++ servers built from source in the QEMU boot test; S7 service manager, sandboxes, remote admin and remote signed updates; S8 the first real R740 (its own network card and disk controller, USB keyboard for the iDRAC console); S9 a JavaScript runtime and Postgres, long term and optional.
- Depends on P1 (storage), P3 (processes, credentials, broker), P4 (drivers and networking) and P5 (updates). Only S1 can start now.
- The design note lists what each area (kernel core, drivers, storage, security and recovery, desktop) must supply, and what the owner can do with the machines meanwhile (run a mainstream Linux server distribution, where the Guts & Bolts servers already build).

**Exit criteria (first milestone, S6):** in a QEMU server machine with several cores and two NUMA nodes, StarstruckOS boots headless to a serial console and runs `GutsAndBoltsServer`, built from source, as an unprivileged service that accepts TCP connections from the test harness.

### P9 — Live disc image and installer

Goal: one `.iso` file that starts StarstruckOS from a DVD-R or a USB stick, offers "Try it now" (live mode that leaves nothing behind on the PC, like Tails) or "Install to this PC", and later installs it. Design: `docs/architecture/live-image.md`.

- Done (Dec 21, 2026): L1 `make iso` builds a hybrid UEFI image (El Torito for discs, GPT with an EFI System Partition for USB sticks) with a try/install boot menu; `make test-iso` boots it under OVMF as a DVD and as a USB stick and checks it reaches the idle desktop without changing the image. No extra RAM.
- Done (Dec 21, 2026): L2 the loader passes the live disc entry's `live` word to the kernel as a boot-information flag; `starstruck_live_mode()` answers before drivers start; CI checks the disc boot is live and a disk boot is not.
- Done (Dec 21, 2026): L4 kernel half: in live mode, Shut down and Restart zero all usable RAM, the framebuffer and the kernel's writable data before powering off; `make test-iso` reads guest RAM after a live shut down and finds none of the planted markers.
- Next: L3 no disk writes in live mode and a capped RAM folder; L4 wipe on media removal (needs Drivers); L5 signed manifest and Secure Boot for the image; L6 opt-in encrypted saved work; L7 installer (QEMU scratch images only in tests).
- Not amnesic yet: today it is only safe on real PCs because the kernel has no drivers for their disks; in VMs with virtio disks it still writes saved-work and test disks. The design note lists the honest limits (firmware, cold boot, power cuts) and what each area must supply.

**Exit criteria (first milestone, L4):** in QEMU, a live boot with writable virtio, SATA and USB disks attached leaves every disk byte-identical, and pulling the boot USB stick wipes the kernel's RAM and powers off.

## 4. Immediate implementation sequence

The next storage milestone is **P1: exercise the existing ext2 write path through the real QEMU UEFI boot flow**. FAT16/FAT32 already have a controlled write path with flush ordering, crash-injection host tests, and a two-boot persistence check on a disposable QEMU disk. The ext2 write implementation has host-side crash tests; the remaining integration step is to prove it against the QEMU virtio-blk path without weakening the existing FAT and read-only filesystem checks.

Suggested PR sequence:

1. Add a dedicated writable ext2 partition to the disposable QEMU test image; never use a host disk.
2. Exercise create, replace, and delete operations through the kernel's block-device and filesystem interfaces.
3. Verify flush ordering and reboot persistence; inspect the image after QEMU exits with standard ext2 tools.
4. Keep the FAT path and all read-only FAT/exFAT/NTFS tests green, including refusal paths for unsupported or unsafe writes.
5. Document the exact ext2 feature limits and failure behavior before exposing ext2 writes to ordinary applications.

Saved work (Dec 21, 2026): with a user data disk attached (`make run-uefi` makes one), Files, the notes Notepad saves there and the Settings Privacy choices are saved after each change and loaded at the next start, in one crash-safe file on a FAT16 volume (`storage/user_data.rs`, `kernel/x86_64/user_data.c`). `make test-uefi` checks a save, a restart that loads it, and that a restart with no changes writes nothing. QEMU only. Not saved yet: unsaved Notepad text, window positions, sound volume and other pages' choices. A save cut off by a crash keeps the previous save readable, and the next start repairs the disk automatically (frees the space the cut-off save left in use, keeps the last full save) and turns saving back on; damage a cut-off save cannot leave keeps saving off with nothing changed. The same file also keeps the first-boot setup-state record (slots A and B) and the account name, with save and load calls for setup and the desktop (`kernel/x86_64/user_data_store.h`, docs/architecture/storage.md); setup and the desktop do not use them yet.

Do not start package installation, user-account persistence, or system-update transactions until storage, process isolation, the privilege broker, and rollback prerequisites exist. Windows program execution (P7 beyond W1) likewise waits for persistent storage and the general process loader.

## 5. Definition of done for every milestone

- The change is isolated on a branch created from the latest `main`.
- Interfaces, invariants, memory ownership and failure behavior are documented.
- Host tests cover boundary and adversarial inputs.
- QEMU/OVMF tests cover the real integration path where applicable.
- The exact PR head passes required CI; merge conflicts are resolved before merge.
- README and architecture docs accurately distinguish implemented behavior, tested behavior and future design.
- No physical-host disk, firmware setting, voltage, clock or other irreversible host state is modified by automated tests.
