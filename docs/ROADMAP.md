# StarstruckOS Roadmap

**Status reviewed:** 2026-12-16  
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

## 1. Verified baseline — reviewed 2026-12-16

The repository has advanced substantially since the Dec 14 status snapshot. The following describes what is present in source and what has a host-test or emulator-test path. A QEMU test is not evidence of physical-hardware compatibility.

| Subsystem | Current verified state | Remaining boundary |
|---|---|---|
| Boot | x86-64 UEFI loader with bounded configuration parsing, ELF staging/loading path, boot menu, memory-map handoff and kernel entry; OVMF integration tests. Legacy BIOS remains experimental. | Physical firmware matrix, production installer, full recovery fallback integration. |
| Boot security | Boot manifest parser, SHA-512 image verification and Ed25519 signature verification are integrated into the UEFI boot path. Secure Boot or a build-time flag can require signed images. | Production key lifecycle, protected minimum security version, signed release manifests and fallback integration. |
| Memory | PMM, VMM, address spaces, heap, guarded kernel stacks, frame metadata; UEFI boot-services memory is reclaimed. | Stress/fragmentation testing, user memory lifecycle hardening and SMP-safe allocators. |
| Performance | A low-end QEMU performance-budget workflow is required in CI; renderer/back-buffer and metadata reductions have been made. | QEMU instruction-count timings are not physical hardware benchmarks; real hardware measurements remain future work. |
| Interrupts and platform | IDT/ISR, exception diagnostics, TSS, PCI mechanism-1 access and bounded PCI enumeration. | Broader interrupt routing, APIC/MSI/MSI-X, device lifecycle and real-hardware validation. |
| Execution | Ring-3 entry and ELF process launch groundwork; cooperative single-CPU scheduler; process-owned handle tables, close/duplicate calls, bounded IPC channels, and a two-program channel smoke test. | No preemptive scheduler, SMP, general parent-to-child launch/handle passing, complete credentials, waits or service manager. |
| Rust migration | `no_std` Rust kernel crate now includes storage, virtio, display/audio drivers, PS/2/PIC/PIT support, task/context/runtime, handle/IPC, setup/security logic and WRAITH libraries. | Kernel remains mixed C/Rust; C ABI boundaries and many desktop/kernel components remain. |
| Storage | QEMU virtio-blk read/write/flush path; MBR/GPT parsing; FAT12/16/32, ext2, exFAT and NTFS read-only readers; FAT16/32 create/replace/delete/directory operations with crash tests; FAT16 QEMU write-and-reboot persistence test. ext2 write operations have host/crash tests. | ext2 write integration at QEMU boot remains next; persistent filesystem is not yet mounted as the desktop's general VFS/root; no physical-disk validation. |
| Input | Rust PS/2 controller, keyboard decoder/queue, mouse probe/decoder and pointer queue; existing desktop pointer interaction. | Shared input-event service, USB HID, hotplug, touchpad and physical-device matrix. |
| Display | GOP framebuffer and software renderer with back buffer, clipping/partial redraw improvements; Rust display-driver contract and QEMU virtio-gpu 2D driver now drive the desktop in QEMU. | Production compositor/protocol, robust GPU reset/fault handling and real Intel/AMD/NVIDIA drivers. |
| Desktop/apps | Glass-style windows, Start menu/orb, taskbar running indicators, Settings pages, Task Manager, File Explorer opening text files in Notepad, standalone Notepad and Calculator. Fyxa art integration is proposed in draft PR #287. | Applications are not yet a complete isolated user-space app ecosystem; several settings pages still use placeholder or contract data; mascot PR awaits owner approval. |
| Audio | Rust audio engine and Intel HD Audio controller/codec path under QEMU; device inputs/outputs listed, test tone verified from a recording, volume/mute applied, virtual surround and driver restart tested. | QEMU codec only; no physical sound-card matrix, microphone capture, virtio-sound or separate user-space audio service. |
| Security and setup | Boot manifest signing/verification, signed update-bundle verification, A/B slot decision logic, first-boot setup rules/defaults, Fyxa per-step permission checks, account-name validation. | A/B state and setup logic are not yet fully wired to protected persistent storage, health confirmation, credentials or a privileged broker. |
| WRAITH | Rust library pieces for SHA-256, definitions validation, pattern matching, launch decisions and quarantine record handling; app icon exists. | No running isolated WRAITH service, process-loader hook, protected quarantine store, trusted prompt path or complete Protection UI. |
| Fyxa Sentinel | Architecture and validation contracts; recovery permissions and repair-policy groundwork. | No independently bootable recovery image/kernel, persistent crash/boot-state integration or functioning repair service. |
| Networking | No complete network stack or network driver. | Virtio-net, Ethernet, IP, TCP/UDP, DHCP, DNS, TLS, firewall and application network permissions remain. |
| Windows compatibility | Architecture/design only. | StarstruckOS cannot currently run Windows .exe programs. |

### Recent development since the previous handoff

The merged work through PR #301 materially changes the plan:

- **Storage:** virtio-blk discovery, transport, queues, DMA reads/writes and flush; partition parsing; FAT, ext2, exFAT and NTFS readers; FAT write operations and a QEMU reboot-persistence test; ext2 mutation logic with host-side crash testing.
- **Kernel/processes:** per-process handle ownership, lifecycle cleanup, close/duplicate system calls, bounded message channels and a QEMU test in which two separate user programs exchange messages.
- **Drivers:** Rust ports of PS/2 keyboard/mouse and PIC/PIT logic; a Rust display-driver interface; QEMU virtio-gpu 2D desktop output; Intel HD Audio discovery and playback controls in QEMU.
- **Desktop:** performance work on frame metadata, back-buffer rendering and partial redraws; glass window/taskbar/start-menu work; Settings, Task Manager, Notepad, Calculator and Explorer-to-Notepad integration.
- **Security:** boot-manifest signature verification, update-bundle signing/checking, A/B update-state logic, first-boot setup policy and Fyxa permission checks; WRAITH's core scanning/definition/quarantine logic.
- **CI:** the latest `main` commit `089955f47b04` has six visible workflows completed successfully: Rust kernel foundation, build and boot, UEFI application boot, bootloader contract, low-end performance budget and audio validation.

The single open PR at review time is **#287**, a draft Fyxa mascot integration. Its description explicitly says not to merge until the owner approves the mockups. Keep it open and do not treat it as shipped until that approval is given and its checks pass.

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

### P1 — Persistent storage and filesystem integration (active; block path and FAT persistence implemented)

The RAM VFS remains the desktop's current namespace, but persistent storage is no longer at the block-device or basic filesystem-prototype stage. QEMU virtio-blk reads/writes/flushes, partition parsing, four filesystem readers and crash-conscious FAT mutations now exist. The remaining blocker is completing and validating ext2 writes in QEMU, then mounting persistent volumes through a safe VFS integration without making a damaged data disk boot-critical.

1. Define a Rust-first block-device contract with fixed logical-block size, capacity, checked LBA ranges, bounded buffers, and explicit I/O errors.
2. Add host tests for range overflow, zero-length requests, unaligned buffers, device-capacity boundaries, and short/error transfers.
3. Add a QEMU-only virtual block device backend and disposable disk-image test harness. Do not bind it to a host disk.
   - Progress: read-only virtio PCI discovery (`rust/kernel/src/virtio`) identifies virtio functions, decodes BARs without sizing them, and parses the modern capability list with bounded, host-tested validation. The transport layer (`virtio/transport.rs`) runs the reset, status and feature handshake up to FEATURES_OK through an abstract register interface, with bounded polling and host tests against a simulated device. `virtio/queue.rs` manages a bounded split virtqueue (power-of-two size up to 256, chains up to 16 buffers) and validates every completion the device reports. The UEFI boot test (`make test-uefi`) now attaches a disposable, read-only 1 MiB QEMU virtio-blk disk, and the kernel runs a read-only PCI scan at boot that finds it through the Rust probe. The scan itself reads configuration space only. After the scan, `virtio/blk.rs` performs the first DMA read: the kernel maps the device's register windows uncached (`starstruck_vmm_map_mmio_page`, which refuses PMM-managed RAM), allocates two DMA pages, turns on bus mastering for that one device with legacy interrupts masked, and the Rust driver negotiates features, programs one polled queue, sets DRIVER_OK, reads sector 0 and resets the device before the kernel restores the PCI command register and frees the pages. Every wait is bounded, and the boot test checks the scratch disk's signature. The boot test also attaches a second, writable 1 MiB scratch image, created fresh on every run. The driver can now write sectors (`VirtioBlk::write_sector`), but refuses whenever the device offers VIRTIO_BLK_F_RO, and the kernel only writes through `scratch_write_check`: it writes nothing unless sector 0 starts with the writable scratch signature, never writes sector 0, writes a fixed pattern to one sector (now sector 40, between the GPT and the first partition), reads it back and compares. After QEMU exits, the test checks on the host that the pattern reached the writable image and that the read-only image is unchanged. This is verified under QEMU only, not on physical hardware. The driver negotiates VIRTIO_BLK_F_FLUSH and sends flush requests; the scratch write check refuses a disk that cannot flush and flushes after each write before reading it back. A second QEMU run in `make test-uefi` checks the refusals at boot: a disk with the writable signature attached read-only is refused as read-only, a writable disk without the signature is only read, and the host confirms neither image changed. `VirtioBlockDevice` now connects the driver to the Rust block-device layer (`storage::block::BlockDevice`): the block layer validates every transfer first, the adapter runs it one sector at a time, and any device failure halts it until the device is set up again. At boot the scratch check also writes and verifies the next two sectors through this layer, and the host checks the image afterwards. `storage/partition.rs` now parses MBR and GPT partition tables read-only through that layer, with host tests for malformed, truncated, overlapping and out-of-range tables (see `docs/architecture/storage.md`, Phase C). At boot the kernel now reads the read-only scratch disk's partition table through this layer: `make test-uefi` gives that disk a GPT made by `sfdisk` (now three partitions) and a marker in the first partition, the kernel reports both partitions and reads the marker through `PartitionDevice`, and the host checks the image's SHA-256 is unchanged afterwards. The scan also checks the backup GPT header and entry array at the end of the disk against the primary (`check_gpt_backup`) and reports a damaged or mismatched backup without repairing it; the boot test checks that the `sfdisk` backup verifies. QEMU only. Choosing and parsing the first read-only filesystem format inside a partition is the next step.
4. Select and document the first on-disk filesystem format only after the block contract and crash-consistency requirements are reviewed.
   - Decided Dec 14, 2026: read-only FAT (FAT12/16/32) first, then read-only ext2, behind one `storage::fs::FileSystem` interface. Writes wait for the crash-consistency work in item 5. Progress: the interface and the FAT reader are in `rust/kernel/src/storage` with host tests (see `docs/architecture/storage.md`, Phase C); the read-only ext2 reader is in `storage/ext2.rs` with host tests. A read-only exFAT reader (`storage/exfat.rs`) followed with host tests. A read-only NTFS reader (`storage/ntfs.rs`) for Windows drives followed, with host tests and a CI check against volumes made by ntfs-3g. At boot the kernel reads one file each from a FAT12, an ext2, an exFAT and an NTFS partition on the QEMU scratch disk (QEMU only).
5. Implement mount/read/write/create/delete tests, metadata validation, and recovery from interrupted writes.
   - Design written Dec 14, 2026 (`docs/architecture/storage-write-safety.md`): shadow writes with one directory-entry sector as the commit point, flushes at each ordering point, a dirty bit, and crash-injection tests. FAT first, then ext2. Done so far: block-layer `flush`, virtio-blk flush support, the crash-test device, FAT16/FAT32 cluster allocation with the dirty bit and FSInfo handling, replacing an existing file's contents, creating files (8.3 and long names), deleting files, and creating and deleting empty folders (host-tested, also checked with `fsck.fat`). At boot in QEMU the kernel now writes one file to a FAT16 partition on the disposable writable scratch disk, and the host checks it with `fsck.fat` and `mtools` (QEMU only, not physical hardware). A second QEMU boot on the same disk reads the boot count the first boot wrote and writes it back one higher, so the write is shown to survive a reboot. New files can have long names, like `My Notes.txt`, with a short alias such as `MYNOTE~1.TXT` (checked with `fsck.fat` and `mdir`). ext2 writes have started: the clean/not-clean superblock state, block and inode allocation, creating, replacing and deleting files, and creating and deleting empty folders are host-tested (including crash tests) and cross-checked with `e2fsck` and `debugfs`. Writing to ext2 at boot in QEMU is next.
6. Keep the existing RAM VFS available as an early-boot and recovery fallback until persistent storage is reliable.

**Exit criteria:** FAT16/32 write-and-reboot persistence already passes on disposable QEMU media. P1 is not complete until ext2 writes also pass QEMU reboot and filesystem-check tests, persistent volumes can be mounted through the VFS with read-only-by-default policy, and interrupted writes/corrupt metadata are shown not to damage unrelated data. No physical disk has been validated.

### P2 — Rust-first kernel migration

- Inventory each C subsystem, its callers, ABI, invariants, tests and hardware dependencies.
- Port leaf-level bounded parsers and pure policy logic first.
- Move storage metadata and filesystem validation into Rust before attempting driver or allocator rewrites.
- Add narrow typed FFI wrappers and document every unsafe invariant.
- Migrate one kernel subsystem per PR; retain the existing implementation until parity is demonstrated.
- Progress: task context, task manager, task runtime bookkeeping, guarded kernel stacks and virtual range allocation are in Rust behind the original C headers. Syscall decoding and `write` argument validation moved to `rust/kernel/src/syscall_args.rs` (Dec 14, 2026); the C dispatcher keeps the live-state checks and the user copy, and a C parity test checks the Rust constants against the C headers. The user-process launch fields are now private behind the lifecycle API in `user_process.h`, with a build check that keeps their layout header out of other kernel code (Dec 14, 2026). The frames behind the initial frame's code and stack pages are now pinned while a process is bound to a scheduler task (Dec 14, 2026). Next kernel-core candidate: the live dispatcher checks once the scheduler and process structures have Rust views. Further Rust ports now include the legacy PIC/PIT setup, PS/2 controller and mouse/keyboard paths, pointer queue, virtio PCI/transport/queue/block/GPU code, display interface, Intel HD Audio driver layers, storage/filesystem parsers and writers, and the WRAITH library. These ports do not mean the full kernel has been migrated; C remains substantial, including much of the desktop and live kernel integration.

**Exit criteria:** each migrated component has parity tests, documented FFI boundaries, no unexplained unsafe blocks, and passes the same QEMU runtime checks.

### P3 — Process and service foundation

- Complete ring-3 process lifecycle and syscall validation; distinguish smoke-test entry from supported process execution.
- Add kernel-enforced credentials, authenticated local IPC, handle ownership and resource limits.
- Add a deterministic service manager and per-service memory/CPU budgets.
- Keep the desktop and ordinary applications unprivileged.
- Implement the default-deny privileged broker before exposing administrative operations.
- Progress: a fixed-size, generation-checked per-process handle table with kinds and rights exists in Rust (`rust/kernel/src/handle_table.rs`, Dec 15, 2026); see `docs/architecture/handles.md`. Each user process can now own one table; destroy refuses while handles are open, and `starstruck_x64_user_process_reap` finishes an ended process in order (exit status, reap, close handles, destroy). The ring-3 boot smoke uses it with a real handle (Dec 15, 2026). Programs launched from ELF files get an empty table at launch (Dec 15, 2026). The `close` and `duplicate` system calls work through the table, and each handle holds one object reference (Dec 15, 2026). The first IPC object, a bounded message channel pool, exists in Rust with host tests (`docs/architecture/ipc-channels.md`, Dec 15, 2026). Programs can create channels and send and receive messages through handles (system calls 5 to 7), and `close`, `duplicate` and teardown manage channel references (Dec 15, 2026). The kernel can connect two programs with one channel before they start (each finds its end at the first handle), and the boot test runs two separate programs that talk through it (Dec 15, 2026). Next: a launch call that lets a program start another program and pass it handles.

**Exit criteria:** isolated unprivileged processes can launch, communicate through validated IPC, be terminated/reaped safely, and cannot access another process's memory or privileged operations.

### P4 — Drivers and networking

- Add a storage driver path suitable for QEMU first, then a documented hardware support matrix for NVMe and other devices.
- Implement a bounded network driver and TCP/IP/DNS/TLS stack in separately testable layers.
- Keep the local Browser explicit about offline/network capability until the full path is available.
- Add input, display and audio driver contracts without putting device policy in the kernel hot path unnecessarily.
  - Progress: the PS/2 keyboard queue and Set-1 decoder are ported to Rust (`rust/kernel/src/drivers/ps2_keyboard.rs`) behind the unchanged `keyboard.h` C ABI, and so are the i8042 controller and mouse probe (`drivers/ps2_controller.rs`), the mouse packet decoder (`drivers/ps2_mouse.rs`) and the pointer queue (`drivers/pointer.rs`), and the legacy PIC and PIT setup (`drivers/pic_pit.rs`). Next: one shared input-event contract.
- Add GPU drivers, ending with real Nvidia, AMD and Intel support. Design (Dec 15, 2026): `docs/architecture/gpu-drivers.md`. Order: a Rust display-driver interface with the GOP framebuffer as its first implementation; virtio-gpu 2D in QEMU; a native GPU memory and command interface; one open driver (Intel or AMD) through a Linux kernel interface shim; then Nvidia through its open kernel modules and GSP firmware. Nvidia's Windows kernel driver (WDDM) will not be loaded. The Nvidia app may later open under the Windows layer (P7), with its telemetry blocked by default, but its driver installs cannot work. Nothing here runs on real GPUs yet; QEMU only.
- Add audio drivers and an audio core under the Desktop's audio menu. Design: `docs/architecture/audio.md`. Steps: the audio engine in Rust (device list, default output and input, volume, mute, surround setting, driver details), the real backend for the Desktop's audio menu interface, behind `kernel/x86_64/audio_engine.h` (Dec 15, 2026); then an Intel HD Audio driver for QEMU (find it and start it, listing its outputs and inputs, and play a test tone in QEMU: done Dec 15, 2026); then volume applied to playback; StarstruckOS virtual surround for headphones, computed on the device with no measured data or licence ties; a driver management list (like Device Manager) with safe turn off/on; later microphone input and virtio-sound. Missing audio hardware never blocks boot.

Current driver status (Dec 16): QEMU virtio-gpu 2D now displays the desktop, and QEMU Intel HD Audio supports device discovery, a recorded test tone, volume/mute, virtual surround and output-driver restart. PS/2 keyboard/mouse and PIC/PIT components have Rust implementations. These are emulator-backed milestones, not physical GPU/audio/input support. Networking remains unimplemented.

**Exit criteria:** network and storage functionality is tested in QEMU with fault injection and does not compromise boot, isolation or low-memory behavior.

### P5 — Fyxa Sentinel and secure updates

- Build an independent, deterministic recovery environment before adding AI inference.
- Persist boot-attempt state and crash records with checksums and protected storage.
- Add known-good boot selection and transactional update/rollback.
- Add typed, allowlisted repair plans with preview, explicit authorization, audit records and rollback.
- Add CPU inference only as an optional user-space helper; GPU acceleration is optional, never a recovery dependency.
- Add first-boot setup: the screens that run once after installation to create the owner's local, anonymous account and record their choices, with every privacy, network and Fyxa-acting setting off by default and Fyxa's permissions granted by the owner. Design (Dec 14, 2026): `docs/security/FIRST_BOOT_SETUP.md`. Done: the defaults file `etc/starstruckos/setup-defaults.conf`, checked in `make test` so that no privacy, network or Fyxa-acting setting can default to on; and the setup-state record with its dual-slot selection and boot decision (`rust/kernel/src/setup_state.rs`, host-tested, not yet wired to storage); and Fyxa's permission rules with the executor's per-step check (`rust/kernel/src/fyxa_grants.rs`, host-tested); and the setup flow's screen order and Back/Next/Skip/Change/Finish rules (`rust/kernel/src/setup_flow.rs`, host-tested); and the name rules for user, display and computer names (`rust/kernel/src/account_names.rs`, host-tested). The pure-logic pieces are done; the working setup needs persistent storage (P1), credentials and the privileged broker (P3), and the desktop's screens.
- Add Fyxa WRAITH (Watchful Realtime Analysis and Integrity Threat Hunter), the built-in antivirus: launch checks for programs, local scans for known malware, quarantine and restore, all on the device with no cloud lookups. Definitions arrive inside signed update bundles. Design (Dec 15, 2026): `docs/security/WRAITH.md`. The pure-logic library comes first (`rust/wraith`); the service needs processes and the broker (P3), Storage's "from outside" mark and quarantine area (P1), and the desktop's Protection screen.

Additional status (Dec 16): UEFI boot signature enforcement is integrated; signed update-bundle verification and A/B slot decision logic exist; setup defaults, setup-flow rules, account-name validation and Fyxa permission checks have host tests. WRAITH has a Rust core for definitions, matching, launch decisions and quarantine metadata. These are not yet an end-to-end secure updater, installed first-boot experience, WRAITH service or Sentinel recovery environment. The A/B state is not yet fully wired to durable protected storage and a health checkpoint.

**Exit criteria:** simulated failed boots enter recovery, diagnostics work without a model, and repairs cannot modify protected/user data outside the authorized transaction.

### P6 — Desktop completion and performance validation

- Complete the native application/service model and persistent user settings.
- Build the built-in apps people expect from Windows and Linux: Settings (the control panel), Task Manager, File Explorer improvements, Updates and Security pages, then Notepad and Calculator. Each app is small (under 4 KiB of state, no heap), private (nothing leaves the machine; privacy settings start off) and a thin screen over the kernel's and the security work's own interfaces. Plan, app list and the kernel and security interfaces still missing: `docs/architecture/builtin-apps.md`.
- Progress (Dec 15–16): the glass shell, Start menu/orb, taskbar app indicators, Settings, Task Manager, Notepad, Calculator and Explorer-to-Notepad text-file opening are merged. The QEMU virtio-gpu path now displays the desktop. Updates/Security pages exist, but their data and actions are still partly placeholders/contracts. Fyxa mascot integration is in draft PR #287 and awaits the owner's approval.
- Remaining: a production compositor/display protocol, robust text editing, true user-space app lifecycle and a network-capable browser only after the network stack is ready.
- The QEMU HD Audio driver and Desktop sound controls now have an integrated kernel-side prototype (discovery, test playback, volume/mute, surround and restart). Remaining: move the audio engine to a user-space service after process/IPC foundations mature, add microphone capture and test physical devices; missing audio hardware must not block boot. The audio core (mixer and surround) runs inside the kernel until processes and IPC exist (P3), then moves into this service with the same calls (`docs/architecture/audio.md`).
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

## 4. Immediate implementation sequence

The next milestone is **P1.5: finish ext2 write integration in QEMU**, not the block-device contract. The block contract, QEMU virtio-blk path, partition parser and FAT persistence test already exist.

Recommended sequence:

1. **Ext2 QEMU persistence:** attach a disposable writable ext2 image, write a file through the Rust ext2 implementation, flush, reboot the same image, read it back, and verify with `e2fsck`/`debugfs`. Keep unsupported ext2/ext3/ext4 features explicitly refused.
2. **Storage-to-VFS integration:** define mount policy and ownership; keep system/recovery volumes separate; mount user data read-only by default until an explicit, tested write policy is in place. Preserve RAM VFS as early-boot and recovery fallback.
3. **Process launch and handle transfer:** implement the next P3 step so one unprivileged program can launch another and pass only explicitly selected, rights-reduced handles. Add wait/exit/reap tests and enforce address-space ownership.
4. **Privilege and service foundation:** complete credentials, authenticated IPC, default-deny privileged broker, service manager and resource limits before allowing desktop apps or WRAITH to perform privileged operations.
5. **Driver contracts and networking:** unify keyboard/mouse events, then implement virtio-net and a separately tested network stack. Keep browser and App Store network functions disabled until the complete path exists.
6. **Audio and display hardening:** keep current QEMU virtio-gpu and HDA paths behind stable interfaces; add reset/error tests and only then move audio into a user-space service.
7. **Security integration:** connect A/B slot logic, signed update bundles, protected boot-state persistence and a real health checkpoint. Build the independent Sentinel recovery image before enabling repair automation.
8. **WRAITH service:** integrate the existing Rust library only after process isolation, read-only file handles, trusted launch prompts and protected quarantine storage exist.
9. **Desktop integration:** replace placeholder settings data with real service-backed state, complete text editing and native application lifecycle, then make the browser network-capable.
10. **Physical hardware validation:** after QEMU contracts are stable, create a controlled hardware matrix. Do not infer physical GPU/audio/storage support from emulator success.

Windows `.exe` compatibility remains a long-term independent program (P7). Do not let it displace the storage, process, driver, security and networking dependencies above.

## 5. Definition of done for every milestone

- The change is isolated on a branch created from the latest `main`.
- Interfaces, invariants, memory ownership and failure behavior are documented.
- Host tests cover boundary and adversarial inputs.
- QEMU/OVMF tests cover the real integration path where applicable.
- The exact PR head passes required CI; merge conflicts are resolved before merge.
- README and architecture docs accurately distinguish implemented behavior, tested behavior and future design.
- No physical-host disk, firmware setting, voltage, clock or other irreversible host state is modified by automated tests.
