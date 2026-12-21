# StarstruckOS Security and Recovery Design

**Status:** design only, written 2026-12-14 against `main` at `6ddf793`. Nothing in this document is implemented unless it says "exists today".
**Threat model:** [THREAT_MODEL.md](THREAT_MODEL.md).
**Builds on:** [privilege-management.md](../architecture/privilege-management.md), [privacy.md](../architecture/privacy.md), [fyxa-sentinel.md](../architecture/fyxa-sentinel.md), [package-management.md](../architecture/package-management.md), [bootloader.md](../architecture/bootloader.md), [address-spaces.md](../architecture/address-spaces.md).

This document ties the existing security-related architecture notes into one plan and fills the two parts that had no design yet: **how the boot chain is authenticated** and **how base-system updates are verified and rolled back**. It ends with the list of things other areas (kernel core, storage, drivers, desktop) need to provide, so they can plan for them.

## 1. Principles

1. **Local-first, no telemetry.** Every security feature works offline. Nothing in this design sends identifiers, logs, or usage data anywhere.
2. **Default deny.** A process, service, or AI plan can do only what it was explicitly granted.
3. **Authority comes from the kernel or a signature, never from the input.** A message's claimed sender, a file's claimed version, or a model's claimed confidence is not trusted.
4. **Deterministic code acts; AI only advises.** Fyxa stays out of ring 0 and never executes anything itself.
5. **Keep a way back.** No update or repair runs without a known-good state to return to.
6. **Use maintained cryptography.** No home-made primitives. Library choice is recorded as a decision before code (§4.6).
7. **Never brick the machine on purpose.** Security checks that fail lead to a clear message and recovery options, not a silent halt.

## 2. Process isolation and permissions

The address-space, W^X, syscall-validation, and fault-containment groundwork exists today (see [user-mode-readiness.md](../architecture/user-mode-readiness.md)). This section defines what goes on top.

### 2.1 Credentials

- Each process gets a **kernel-owned credential** when it is created: user ID, group IDs, session ID, and a small set of flags. Processes cannot write it.
- A child inherits its parent's credential unless the creator is the privileged broker, which may start a process with a different credential through a typed operation.
- There is no `setuid` bit and no way to raise one's own credential. Elevation happens only by asking the broker (see [privilege-management.md](../architecture/privilege-management.md)).

### 2.2 Handles and capabilities

- Access to kernel objects (files, IPC endpoints, devices, address spaces, other processes) is through **handles** in a per-process table. Each handle has a **rights mask** (for example read, write, map, duplicate, transfer).
- A process cannot name an object it holds no handle to. There is no global namespace that bypasses handles inside the kernel.
- Handles can be duplicated only with equal or fewer rights, and passed to another process only over IPC.
- Every syscall that takes a handle checks the rights mask before doing anything.

### 2.3 Syscall policy

- Each new syscall must document: arguments, which are user pointers, maximum sizes, required handle rights, errors, and the threat-model boundary it touches.
- User pointers are only ever accessed through the bounded, pinned copy helpers.
- A per-process **syscall filter** (an allowlist bitmap set at launch, can only shrink) lets the service manager start services with fewer syscalls than ordinary apps.

### 2.4 IPC

- The kernel stamps every message with the **sender's credential and process ID**. Receivers use that stamp, never fields in the message body.
- Endpoints are handles, so a client can only talk to services it was given.
- Message size is bounded; handle transfer is explicit and counted.

### 2.5 Resource limits

- Per-process limits on memory pages, handles, threads/tasks, and IPC queue depth, enforced in the kernel.
- A process that hits a limit gets an error, not a kernel panic.

### 2.6 Application permissions

User-facing permissions (files, camera, microphone, network, location) from [privacy.md](../architecture/privacy.md) are implemented as handles granted by a permission service, after a prompt the user sees on a **trusted path** (a part of the desktop that ordinary apps cannot draw over or fake). Granting is logged; revoking closes the handles.

## 3. Hardening the kernel boundary

Recommended order, smallest first. These belong to the kernel-core area; they are listed here because user-mode growth should wait on the first two.

1. Turn on **SMEP** (kernel never executes user pages) when the CPU supports it.
2. Turn on **SMAP** (kernel never reads/writes user pages by accident). The current copy helpers already use supervisor aliases, so they keep working; any future direct access must use `stac`/`clac` in one audited place.
3. Turn on **UMIP** so user code cannot read descriptor-table addresses.
4. Decide on **Meltdown handling**: page-table isolation for affected CPUs, or document them as unsupported.
5. Enable the **compiler stack protector** for kernel C code with a kernel-provided `__stack_chk_fail` that records a crash and halts.
6. Later: kernel address randomization, once there is general user code worth defending against.

## 4. Authenticated boot chain

### 4.1 Goal

When UEFI Secure Boot is enabled, every stage runs only code signed by a trusted StarstruckOS key, at or above the minimum allowed version. When it is disabled (development), the system still boots but says clearly that it is unverified.

### 4.2 Chain

```
UEFI firmware (Secure Boot db)
  └─ verifies → StarstruckOS UEFI loader (signed PE/COFF)
        └─ verifies → boot manifest (Ed25519 signature, pinned key in loader)
              ├─ hash → kernel ELF
              ├─ hash → initrd (if any)
              └─ hash → Sentinel recovery image
```

- **Stage 1:** firmware checks the loader with standard Secure Boot. The project provides its own signing key; the owner enrolls it (or their own key) in firmware. StarstruckOS never enrolls keys or changes Secure Boot settings automatically.
- **Stage 2:** the loader reads a small **boot manifest** from the ESP, checks its signature with a public key compiled into the loader, then checks each image's hash before it is staged. One signature check, then cheap hash checks.
- The kernel itself does not re-verify; it trusts the loader that the firmware verified. The recovery image is verified by the same loader before Sentinel boots.

### 4.3 Boot manifest (proposed fields)

| Field | Purpose |
|---|---|
| magic, format version | Reject unknown formats |
| key ID | Which pinned key signed it |
| release ID and build ID | Shown in the boot menu and logs |
| security version number (SVN) | Anti-rollback, see §4.4 |
| per-image entries: role, path, size, SHA-512 | Bind each file to the signature |
| signature | Ed25519 over everything above |

Parsing rules: fixed maximum size, fixed maximum entries, no duplicate roles, paths limited to the ESP and with no `..`, all sizes and offsets overflow-checked. The parser is pure C (or Rust) with host tests, separate from the crypto call.

### 4.4 Anti-rollback

- The loader refuses a manifest whose SVN is below the **minimum SVN** stored in the protected boot-state area.
- The minimum SVN is raised only after a new release has booted and passed its health checkpoint (§5.3), so a bad update can still roll back to the previous good release.
- The SVN only increases for releases that fix security bugs. Ordinary releases keep the same SVN so rollback stays possible.
- Firmware variables or a TPM monotonic counter may back this up later; they are optional and never required to boot.

### 4.5 Development and failure behaviour

| Secure Boot | Manifest result | Behaviour |
|---|---|---|
| On | Valid | Normal boot |
| On | Bad signature, hash mismatch, or SVN too low | Do not boot that entry. Offer the previous known-good entry or Sentinel recovery, with a clear error code |
| Off | Valid | Normal boot |
| Off | Missing or invalid | Boot only after an "UNVERIFIED" warning in the boot menu; recorded in the boot log |

The legacy BIOS path is never treated as verified.

The loader also enforces when built with `BOOT_REQUIRE_SIGNED=1`, so a test or release build can require signatures without Secure Boot. Until A/B slots exist (§5.3), a refused kernel is not started: the screen shows the reason and the loader goes to its existing diagnostics fallback instead of offering another entry.

### 4.6 Cryptography decision

Decided Dec 14, 2026: Monocypher 4.0.3 for Ed25519 and SHA-512. See [CRYPTO_DECISION.md](CRYPTO_DECISION.md).

Needed: Ed25519 verification and a hash function in the freestanding UEFI loader (C today) and later in Rust user space and the updater. Candidates: a small, audited C library such as Monocypher, or a maintained Rust crate built for `no_std`. The choice goes in a short decision record with: audit status, licence, size, constant-time properties, and how it is pinned and updated. Signing keys are never stored in the repository; CI uses a separate throwaway test key.

### 4.7 Optional measured boot

If a TPM is present, the loader may also extend its measurements (manifest hash, SVN) into a PCR for later local use such as disk-encryption key release. This is optional, local only, and never a boot requirement. No remote attestation is planned.

## 5. Base-system updates

Package installs are covered by [package-management.md](../architecture/package-management.md). This section covers the separate path for the **bootloader, kernel, recovery image, broker, and trust roots**, which ordinary packages may never replace.

### 5.1 Update bundle

- One signed **update manifest** in the same family as the boot manifest, plus the files it lists.
- Extra fields: target slot layout version, minimum previous version it can upgrade from, and a **signed freshness timestamp** with an expiry so a mirror cannot freeze a machine on an old release unnoticed.
- Bundles can come from local media (USB, file) or, later, the network. Trust comes only from the signature; HTTPS is only transport.
- Update requests send no device ID, account, hardware inventory, or usage data. A plain "give me the latest signed index" request is enough.
- Format and checker done Dec 14, 2026: see [UPDATE_MANIFEST.md](UPDATE_MANIFEST.md). Every file is checked against the signed list before anything is written.

### 5.2 Keys

- **Offline root key**, kept off any networked machine, signs a short list of online signing keys with expiry dates.
- **Online signing keys** sign releases. A signed **revocation list** can withdraw a key early.
- The loader and updater pin the root key's public half. Rotating the root key needs a record signed by both the old and new root keys (done Dec 21, 2026: [KEY_LIST.md](KEY_LIST.md#replacing-the-root-key)).
- Key list format and checker done Dec 21, 2026: see [KEY_LIST.md](KEY_LIST.md). A key is withdrawn by a newer list (higher sequence) that leaves it out; machines store the highest sequence, so older lists are refused. Keys have time windows (applied by the updater, not at boot) and uses (boot, update, WRAITH definitions).

### 5.3 A/B slots and trial boot

1. Verify the whole bundle (signature, hashes, freshness, SVN, upgrade path) **before writing anything**.
2. Write the new release into the **inactive slot**, flush, verify the hashes again by reading back.
3. Mark the new slot as **trial** in the boot-state record: `ATTEMPT_PENDING` with an attempt counter (the record format in `boot/state/boot_state.h` exists today).
4. Reboot into the trial slot. The kernel commits **`HEALTHY`** only after reaching a defined health checkpoint (desktop or service manager up), not at handoff.
5. If the checkpoint is not reached after N attempts (default 2), the loader switches back to the previous slot and records `UPDATE_FAILURE`.
6. After a healthy trial boot, the new slot becomes default and the minimum SVN may be raised.

The logic for steps 3 to 6 is in `boot/state/update_slots.{h,c}` ([UPDATE_SLOTS.md](UPDATE_SLOTS.md)). It keeps its own small A/B record next to the boot-state record above, so the attempt record stays generic.

The previous slot is never overwritten until the new one has passed step 4. Sentinel's recovery image has its own A/B pair and is updated separately, so a bad OS update can never take recovery down with it.

### 5.4 User control

Security updates explain what they change and whether a restart is needed. The owner chooses when non-emergency updates install. Automatic updates are opt-in.

The rules behind Settings › Updates (automatic checks off by default with a 30-day local reminder, when to install, pause, roll back, history) are in `rust/kernel/src/update_settings.rs`, with what the page shows in [UPDATE_SETTINGS.md](UPDATE_SETTINGS.md). Done Dec 15, 2026.

## 6. Recovery (Fyxa Sentinel) security

[fyxa-sentinel.md](../architecture/fyxa-sentinel.md) defines the recovery flow. These are the security rules that apply to it.

### 6.1 Deterministic first

Sentinel must diagnose and run every supported repair with **no model at all**. The model only helps explain findings and suggest a plan.

### 6.2 The model is untrusted

- Logs, crash text, file names, and config files the model reads may contain attacker-written text (prompt injection). So model output never carries authority.
- The model can only emit a **typed repair plan**: a list of operations from a fixed allowlist, each with typed arguments (slot IDs, package IDs, service names), never paths to arbitrary files, shell text, or scripts. The wire format and its checks are in [REPAIR_PLAN.md](REPAIR_PLAN.md) (`rust/kernel/src/repair_plan.rs`).
- The **policy engine** checks each step against the allowlist, its preconditions, and the authorization level:

| Level | Examples | Needs |
|---|---|---|
| Automatic | Boot previous known-good slot, roll back a failed update, rebuild caches | Preconditions pass, recovery point exists |
| Confirm | Restore a system config file, revert a driver, disable a failing service | User confirmation on the recovery screen |
| Protected | Filesystem metadata repair, broader rollback | Verified backup, user confirmation, re-authentication if accounts exist |
| Never | Format, repartition, delete user files, reinstall, change Secure Boot keys or firmware | Not offered by the executor |

- Every step must be backed by a **finding** about the same part of the system, sure enough for the step's level; the model's opinion never counts as evidence. See [SENTINEL_FINDINGS.md](SENTINEL_FINDINGS.md).
- The **executor** runs approved steps one at a time, journals each one, verifies the result, and rolls back on failure.

### 6.2.1 No restart loops

The loader stops trying a crashing recovery image after two starts, tries the fallback recovery image twice, then waits on a screen that asks for a recovery USB stick. After three trips into recovery with no healthy start between them, Sentinel asks before every fix. See [RECOVERY_GUARD.md](RECOVERY_GUARD.md).

### 6.3 Local only

- Models run on the CPU by default (GPU optional). Model packages are signed like any other base-system component, size-bounded, and stored in the Sentinel Vault.
- Recovery has **no network by default**. If the owner turns it on (for example to fetch a known-good image), it uses signed bundles only and never uploads crash data or files without separate, explicit consent.

### 6.4 Records

- Boot-state and crash records are inputs from a possibly broken system: validate size, version, checksum, and memory location before use (helpers exist today in `boot/state/`).
- The repair journal is append-only and records operation, target, preconditions, backup reference, result, and rollback result. It never stores passwords, keys, or file contents. The format and the power-cut rules are in [REPAIR_JOURNAL.md](REPAIR_JOURNAL.md) (`rust/kernel/src/repair_journal.rs`).

## 7. What other areas need to provide

These are the dependencies this design has on work outside security and recovery. Nothing here asks anyone to change course; it lists what security will later build on.

| Area | Needed for | What |
|---|---|---|
| Kernel core | §2, §3 | SMEP, SMAP, UMIP; Meltdown decision; stack protector; credential field on processes; per-process handle table with rights; IPC with kernel-stamped sender; resource limits; a defined **health checkpoint** call that user space can trigger once |
| Kernel core | §5.3 | A way for the kernel or early user space to request a boot-state write after the checkpoint |
| Storage | §4.4, §5.3, §6.4 | A small **protected boot-state area** with dual-slot atomic writes and flush (the format exists; the write path does not); an **A/B system slot** layout; read-only mounting for recovery diagnosis; an append-only journal file or area. Everything this area needs from Storage, in one list: [STORAGE_NEEDS.md](STORAGE_NEEDS.md) |
| Storage | Future | Disk encryption design (not started) |
| Drivers | §7 of threat model | IOMMU support before untrusted or hot-plug DMA devices; keep bus mastering limited to owned devices; bounded completion validation (already the pattern in virtio) |
| Desktop | §2.6 | A **trusted path** for permission and password prompts that apps cannot draw over; clear "unverified boot" and "update pending" indicators |
| Bootloader (shared with kernel core) | §4 | Manifest parser and signature check in the UEFI loader (done, #230); trial-slot selection using `update_slots.h` once Storage provides the slots and state area |

## 8. Proposed PR sequence for this area

Small steps, each with host tests, none touching other areas' code unless agreed:

1. This document and the threat model.
2. **Boot manifest format and parser** in `boot/state/` (pure C, no crypto), with malformed-input host tests. Done Dec 14, 2026: see [BOOT_MANIFEST.md](BOOT_MANIFEST.md).
3. **Cryptography decision record** (§4.6). Done Dec 14, 2026: see [CRYPTO_DECISION.md](CRYPTO_DECISION.md), with the signature and hash checks in `boot/state/boot_verify.{h,c}`.
4. **Signature and hash verification** wired into the UEFI loader behind a policy flag, with a CI test key; OVMF tests for valid, tampered, and rolled-back manifests. Done Dec 14, 2026: see [BOOT_MANIFEST.md](BOOT_MANIFEST.md#what-the-loader-does). Fallback to a known-good entry or recovery after a refusal waits for step 5.
5. **Trial-boot state machine** (pure logic): attempt counting, revert decision, SVN raise rule, with host tests. Done Dec 14, 2026 as its own A/B release-slot record: see [UPDATE_SLOTS.md](UPDATE_SLOTS.md), including what it needs from Storage.
6. Wire boot-state reads/writes to storage once the protected area exists.
   - Done first, since it needs no storage: **update manifest format and full-bundle check** (§5.1), Dec 14, 2026, see [UPDATE_MANIFEST.md](UPDATE_MANIFEST.md).
7. Credentials and handles, in step with kernel core's process work.
8. Sentinel: minimal deterministic recovery image under QEMU/OVMF, then the typed plan schema and executor, then the optional local model.
