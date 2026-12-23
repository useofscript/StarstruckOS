# StarstruckOS Threat Model

**Status:** first version, written 2026-12-14 against `main` at `6ddf793`. Live mode (§5.7) and the boot chain rows (§5.2) updated 2026-12-23 against `c51bddf`.
**Owner area:** security and recovery.
**Companion design:** [SECURITY_DESIGN.md](SECURITY_DESIGN.md).

This document says what StarstruckOS protects, from whom, where the trust boundaries are, and which defences exist in the source today versus which are only planned. It is a planning tool, not a claim that the system is secure. Every "Present" entry below was checked against the source at the commit above; every "Planned" entry is design only.

Update this file whenever a change adds a trust boundary (a new syscall, IPC channel, parser of untrusted data, DMA-capable driver, network path, or privileged service).

## 1. Security goals

1. **Isolation.** An unprivileged process cannot read or change another process's memory, the kernel, or privileged state, and cannot take actions outside the permissions it was granted.
2. **Boot integrity.** When Secure Boot is enabled, the machine runs only a bootloader, kernel, and recovery image signed by a trusted key, at or above the minimum allowed version.
3. **Recoverability.** A failed boot or failed update leaves a known-good system or the recovery environment bootable. Recovery never needs the network, the cloud, a GPU, or an AI model.
4. **Bounded repair.** No repair, update, or AI suggestion can change user data or protected system state outside a typed, authorized, logged, and reversible operation.
5. **Privacy.** No telemetry, no hidden network traffic, no device identifiers sent anywhere, and no user data leaving the machine without explicit consent (see [privacy.md](../architecture/privacy.md)).
6. **Fail closed.** Malformed, unsigned, stale, or unexpected input is rejected; the safe outcome is "refuse and explain", never "guess and continue".

## 2. Assets

| Asset | Why it matters |
|---|---|
| User files, settings, and credentials | Confidentiality and integrity of the owner's data |
| Kernel memory and page tables | Total control of the machine |
| Process credentials and handles (planned) | Basis of every permission decision |
| Bootloader, kernel, recovery image, trust keys | Root of boot integrity |
| Boot-state and crash records | Drive the recovery decision; forged records could force or block recovery |
| Update and recovery-point images (Sentinel Vault) | Rollback target; a poisoned image survives "repair" |
| Audit log of privileged and repair actions | Accountability; lets the user see what happened |
| Local AI model packages | Executed as input to recovery planning |
| Availability of a bootable system | A bricked machine is a security failure for a recovery-focused OS |

## 3. Adversaries

| ID | Adversary | Capability assumed | In scope? |
|---|---|---|---|
| A1 | Malicious or compromised application | Runs arbitrary code in ring 3 with one user's permissions; makes any syscall with any arguments | Yes, primary |
| A2 | Malicious data | Crafted disk images, partitions, filesystems, files, ELF binaries, config files, packages, crash/boot-state records | Yes, primary |
| A3 | Hostile AI input or output | Attacker text in logs/files that the local model reads (prompt injection); a model that proposes harmful plans | Yes |
| A4 | Network attacker | Reads, drops, replays, or changes traffic, including update downloads (once networking exists) | Yes, for updates |
| A5 | Stale or malicious update source | Serves an old vulnerable release (rollback), freezes updates, or serves a mirror with altered files | Yes |
| A6 | Brief physical access ("evil maid") | Can boot other media, edit the EFI System Partition, or swap disks while the owner is away | Partly: detect tampering of signed components; disk encryption is future work |
| A7 | Malicious DMA-capable device | A PCI device that writes anywhere in RAM | Not yet: no IOMMU support; see §7 |
| A8 | Compromised firmware, CPU, or hardware | Malicious UEFI, SMM, microcode, or implants | Out of scope; StarstruckOS trusts the platform below it |
| A9 | Microarchitectural side channels | Spectre/Meltdown-class leaks across privilege boundaries | Acknowledged; mitigations tracked in §6 |
| A10 | Compromised project signing key | Signs a malicious release | Reduced by an offline root key, key expiry, and revocation (design); not eliminated |
| A11 | Whoever uses a PC after a live session, or gets the live USB stick | Starts the PC afterwards, reads its disks and firmware settings; may cut the power during a session and read RAM quickly; may change the stick on another computer | Yes, for live mode (§5.7) |

The legacy BIOS boot path has no signature checks and is treated as an untrusted, development-only path.

## 4. Trust boundaries

```
 Firmware (trusted, A8 out of scope)
    │  UEFI Secure Boot (planned use)
    ▼
 UEFI bootloader ──reads── ESP files, boot config, boot-state record   [B1]
    │  boot_info handoff ABI                                            [B2]
    ▼
 Kernel (ring 0) ──parses── disks, partitions, FAT/ext2, virtio rings   [B3]
    │  syscall gate, vector 0x80                                        [B4]
    ▼
 User processes (ring 3) ◄──IPC (planned)──► privileged broker          [B5]
    │                                                    │
 Fyxa (user space, local model) ──typed plan──► Sentinel Repair executor [B6]
    │
 Update / package sources (local media or network, planned)            [B7]
 DMA-capable devices ◄──bus mastering── kernel drivers                   [B8]
 Live disc or USB stick ──boots── loader and kernel, RAM only          [B10]
```

- **B1 Firmware/disk → bootloader.** Everything read from the ESP is untrusted until verified. The loader validates *structure* (ELF64, PE sections, config, memory map) and checks the kernel against a signed boot manifest; in strict mode (Secure Boot on, or a build with `BOOT_REQUIRE_SIGNED=1`) it refuses an unsigned or changed kernel.
- **B2 Bootloader → kernel.** The kernel treats every `boot_info` field as untrusted: versions, sizes, addresses, and the recovery/crash-record pointer are range-checked before use.
- **B3 Storage and devices → kernel.** Partition tables, filesystems, and device completions are attacker-controlled input (A2). Parsers must be bounded and host-tested with malformed input.
- **B4 User → kernel.** The only ring-3 entry today is the DPL3 `int 0x80` gate with `exit`, `write`, and `yield`.
- **B5 Process → privileged service.** Planned. Identity must come from the kernel, never from the message body.
- **B6 AI → repair.** Model output is untrusted data. Only the deterministic executor acts, and only on allowlisted, typed operations.
- **B7 Update source → installed system.** Planned. Trust comes from signatures, not from the transport or mirror.
- **B8 Device DMA → RAM.** Bus mastering is turned on only for one owned device at a time today; there is no IOMMU enforcement.
- **B9 First-boot setup → privileged broker.** Planned. The setup session may create the first account and write initial settings only while no human account exists; see [FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md) §7. Setup never runs in live mode.
- **B10 Live boot medium → PC.** A live session trusts the disc or stick it started from only as far as its signatures go, and must leave the PC as it found it: no writes to the PC's drives or to the stick, nothing left in RAM it controls. See §5.7 and [live-image.md](../architecture/live-image.md).

## 5. Threats and mitigations

Status key: **Present** = in source and tested; **Partial** = some parts exist; **Planned** = design only.

### 5.1 User mode and isolation (B4, B5; A1)

| Threat | Mitigation | Status |
|---|---|---|
| Process reads/writes kernel memory | Shared kernel PML4 entries must be supervisor-only; validator rejects a user bit or divergence | Present |
| Process writes its own code, or runs data | User pages start RW/NX and can only be sealed one way to RO/NX or RX; never W+X | Present |
| Kernel follows a bad user pointer | Bounded, pinned copy helpers through supervisor aliases; user addresses never dereferenced directly | Present (address-space copies) |
| Kernel is tricked into running or reading user pages directly | SMEP / SMAP / UMIP in CR4 | **Missing** (only CR0.WP and EFER.NXE are set) |
| Forged syscall frame or selector | Dispatcher validates CPL3 selectors, RFLAGS, task, CR3, RIP, RSP; `SYSRETQ` disabled | Present |
| Process escapes via fault handling | Validated user-fault records; faulting task is switched off and reaped | Present |
| One process exhausts memory or CPU | Per-process resource limits | Planned |
| Process acts as another user or as admin | Kernel-assigned credentials, handle rights, broker | Planned |
| IPC spoofing or confused deputy | Kernel-stamped sender identity; capability handles instead of names | Planned |
| Kernel stack overflow / corruption | Guard-page reservation for kernel stacks exists; compiler stack protector is off (`-fno-stack-protector`) | Partial |

### 5.2 Boot chain (B1, B2; A2, A6)

| Threat | Mitigation | Status |
|---|---|---|
| Tampered kernel on the ESP | Signed boot manifest listing each image's size and hash, checked against a pinned key before handoff | Present: the loader checks it and refuses in strict mode ([BOOT_MANIFEST.md](BOOT_MANIFEST.md), [CRYPTO_DECISION.md](CRYPTO_DECISION.md)); dev builds without Secure Boot show UNVERIFIED |
| Malformed kernel image or config crashes the loader | Bounded ELF64, PE, config, and memory-map parsers with host tests | Present |
| Rollback to an old, vulnerable signed kernel | Security version number (SVN) in the signed manifest, minimum SVN in protected state | Partial: SVN checked against a minimum built into the loader; the stored minimum waits on Storage's protected area |
| Forged boot-state record forces recovery or hides failures | CRC-checked, versioned A/B record; never read a partial record as success | Partial (validator present, not wired to storage) |
| Forged crash record exploits kernel/recovery parser | Crash-record pointer must lie in a reserved memory-map range; contents validated separately | Present (validation helpers) |
| Attacker boots the legacy BIOS path to skip checks | BIOS path is development-only; release images will not ship it enabled | Planned policy |
| Disabling Secure Boot or changing keys silently | Never done automatically by loader, updater, or Sentinel | Policy in [bootloader.md](../architecture/bootloader.md) |

### 5.3 Storage and devices (B3, B8; A2, A7)

| Threat | Mitigation | Status |
|---|---|---|
| Malicious GPT/MBR/FAT/ext2 structures | Bounded, read-only parsers with malformed-input host tests | Present |
| Test writes damage a real disk | Writes only to a signature-checked QEMU scratch disk; never to a host disk | Present |
| Malicious device completion corrupts the driver | Virtqueue validates every completion; failures halt the device | Present |
| DMA device overwrites kernel memory | IOMMU (VT-d/AMD-Vi) remapping; bus mastering only for owned devices | Partial (no IOMMU) |
| Offline attacker reads the disk | Full-disk or per-user encryption | Planned, not yet designed |

### 5.4 Updates and packages (B7; A4, A5, A10)

| Threat | Mitigation | Status |
|---|---|---|
| Altered update or package | Ed25519 signatures over manifests and content hashes, verified before staging | Planned |
| Rollback or freeze attack | SVN plus signed freshness timestamp and expiry | Planned |
| Interrupted update bricks the machine | A/B slots, trial boot, health checkpoint, automatic revert | Planned |
| Package scripts run as root | No install scripts; typed, declarative actions through the broker | Planned ([package-management.md](../architecture/package-management.md)) |
| Signing key stolen | Offline root key, short-lived online keys, revocation list | Planned |
| Update check tracks the user | Requests carry no device ID, account, or hardware inventory | Planned (privacy rule) |

### 5.5 Recovery and AI (B6; A2, A3)

| Threat | Mitigation | Status |
|---|---|---|
| Recovery depends on a crashed kernel | Separate recovery kernel/runtime | Planned ([fyxa-sentinel.md](../architecture/fyxa-sentinel.md)) |
| Prompt injection in logs makes the model propose a harmful repair | Model output is advisory; typed plan schema; allowlisted executor; user authorization for protected operations | Planned |
| Model or recovery image is tampered with | Signed, size-bounded, version-checked packages | Planned |
| Repair loop never ends | Recovery loop guard, attempt counters | Planned |
| Recovery leaks data to the cloud | No network by default; no uploads without explicit consent | Planned policy |
| Repair destroys user data | Never-autonomous list (format, delete user files, reinstall, change keys); recovery point required | Planned policy |

### 5.6 Known malware and untrusted programs (A1, A2, A3, A5)

Design: [WRAITH.md](WRAITH.md).

| Threat | Mitigation | Status |
|---|---|---|
| Owner starts a known malicious program from outside | Launch check against the hash list and patterns before any code runs; quarantine on an exact match | Planned |
| Owner starts an unknown unsigned program from outside by mistake | One-time "run this?" prompt on the trusted path; allow-list keyed by content hash | Planned |
| A signed package is later found malicious | Hash-list revocation applies to signed packages too | Planned |
| Crafted file attacks the scanner | Bounded, allocation-free parser and matcher; scanner in its own read-only process | Planned |
| Old definitions replayed to hide a detection | Definitions version only goes up; delivered inside signed update bundles | Planned |
| Malware or Fyxa turns protection off | No app API changes WRAITH; Fyxa may only suggest scans or quarantine; pause needs the owner's password | Planned |
| Scans leak data | No network in WRAITH; no hashes or samples leave the device | Planned policy |

### 5.7 Live mode: the disc or USB stick (B10; A2, A6, A11)

Live mode starts StarstruckOS from a DVD or USB stick without installing it. The goal is to leave nothing behind, like Tails. Design and stages: [live-image.md](../architecture/live-image.md). The kernel knows it is live from a boot flag set before any driver starts (`starstruck_live_mode()`); that flag can only add caution, never allow a write.

| Threat | Mitigation | Status |
|---|---|---|
| A live session writes to the PC's own drives | Storage refuses every write in live mode, in the block layer, before any drive driver can act | **Partial**: live flag present; the kernel has no SATA, NVMe or USB storage driver yet, so on a real PC it cannot see those drives. In a VM it still writes to a StarstruckOS saved-work disk. Refusal is Storage's stage L3 |
| A live session changes the USB stick it started from | The loader never writes files or UEFI variables; the same block-layer refusal covers the stick | Partial: loader Present (checked in CI); kernel side waits on L3 |
| Data left in RAM after the session | Wipe all RAM the kernel controls before shut down and restart | Present for the power menu (`make test-iso` reads guest RAM afterwards). Firmware memory is not ours to wipe |
| Stick or disc pulled while running | Removal detection runs the same wipe, then powers off | Planned (Drivers + Kernel core, L4) |
| Power cut or frozen RAM (cold boot) | Nothing an OS can do once power is gone; the wipe only shortens the window | Accepted limit |
| A stick changed on another computer (tampered kernel or loader) | Signed boot manifest on the image, checked by the loader; with Secure Boot on, a loader signed for Secure Boot and refusal of anything unsigned | **Partial**: signing script and a QEMU Secure Boot test from a read-only USB stick exist ([LIVE_DISC_SIGNING.md](LIVE_DISC_SIGNING.md)); `make iso` does not put the signed files on the disc yet (Kernel core) |
| A fake "StarstruckOS" stick made by someone else | Only Secure Boot with keys the owner enrolled can tell; without it, check the image's SHA-256 against the release before writing the stick | Partial: works once the owner adds the StarstruckOS Secure Boot key to the PC (chosen over Microsoft signing; steps in [LIVE_DISC_SIGNING.md](LIVE_DISC_SIGNING.md)); a manual hash check works today |
| First-boot setup runs on the live disc and saves a password or name | Setup only runs on an installed system; in live mode it is skipped and reads or saves nothing | Present (`STARSTRUCKOS: live mode: first-boot setup skipped`, checked by `make test-iso`) |
| The PC's firmware records the stick (NVRAM boot entry) | Not controllable by any OS | Out of scope (A8) |
| A device's DMA writes data back after the wipe | IOMMU, and stopping bus mastering before the wipe | Not yet (A7) |
| A future network leaks the session | No network exists; live mode will need its own network rules when it arrives | Planned policy |

## 6. Known gaps in today's kernel

These are facts about the current source, recorded so other areas can plan for them. None is a bug in a shipped feature; user mode is still limited to fixed boot-time smoke tests.

1. **SMEP, SMAP, and UMIP are not enabled.** Only `CR0.WP` and `EFER.NXE` are set in the UEFI transition. User mode should not grow past the smoke tests without at least SMEP and SMAP (copy helpers would then need `stac`/`clac` or keep using supervisor aliases).
2. **Kernel mappings are present in every user address space** (shared supervisor-only PML4 entries). This is normal, but on CPUs affected by Meltdown it needs either page-table isolation (KPTI) or a documented "affected CPUs unsupported" decision.
3. **No compiler stack protector.** C code is built with `-fno-stack-protector`. Rust code is memory-safe by default but its `unsafe` blocks and the C/assembly boundary are not covered.
4. **No kernel address randomization.** Kernel addresses are fixed and predictable. Low priority while there is no general user code.
5. **No IOMMU.** Any device with bus mastering enabled can write anywhere in RAM.
6. **Boot chain authentication is only half wired.** The loader checks the kernel against a signed boot manifest (strict when Secure Boot is on), but the update and key list checks are not wired in yet, and releases don't sign the loader for Secure Boot yet ([LIVE_DISC_SIGNING.md](LIVE_DISC_SIGNING.md) has the tools and the test).
7. **Boot-state and crash records are not persisted.** Validators exist in `boot/state/`; the storage area and write path do not.
8. **No process credentials, handles, or permission checks.** Everything that runs is effectively trusted.

## 7. Out of scope for now

- Attacks from firmware, SMM, microcode, or hardware implants (A8).
- Hardware fault attacks (rowhammer, glitching). Cold-boot RAM attacks, except that live mode wipes the RAM it controls at shut down and restart (§5.7); a power cut or frozen RAM still beats it.
- Full protection against a stolen, powered-off disk until disk encryption is designed.
- Malicious DMA devices until IOMMU support exists (A7).
- Multi-user servers and remote logins; the target is a single-owner desktop.

## 8. How to use this document

- Every PR that adds a parser of untrusted data, a syscall, an IPC endpoint, a privileged service, a DMA-capable driver, or a network path should say which boundary (B1–B10) it touches and which row in §5 it changes.
- Move a row from Planned to Present only when the code and its adversarial tests are merged.
- Review the whole file at each roadmap milestone change.
