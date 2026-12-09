# Fyxa Sentinel: StarstruckOS Recovery Architecture

## 1. Purpose and guarantee

Fyxa Sentinel is StarstruckOS's independent emergency recovery subsystem. Its purpose is to diagnose failed boots, kernel crashes, damaged system components, and unsuccessful updates, then perform bounded repairs that can be verified and rolled back.

Sentinel is a recovery architecture, not an assertion that software can repair every failure. It cannot guarantee recovery from failed or physically damaged storage, defective RAM, a failed CPU or motherboard, corrupted firmware, power loss during unrecoverable hardware damage, or missing recovery media. It must report when a problem is outside its safe repair capability rather than pretending a repair succeeded.

Sentinel is not hosted inside the primary kernel. A crashed or compromised kernel cannot be trusted to run its own recovery agent.

## 2. Component architecture

- **Sentinel Core**: state machine, boot-failure classification, policy evaluation, and recovery orchestration.
- **Sentinel RAM**: minimal recovery runtime and diagnostics loaded into memory, independent of the installed system volume where possible.
- **Sentinel CPU**: baseline inference and diagnostics that do not require a working GPU driver.
- **Sentinel GPU**: optional accelerated inference, enabled only after the recovery environment establishes that the GPU and its driver path are usable.
- **Sentinel Repair**: deterministic, allowlisted repair executor with precondition checks, transaction journal, verification, and rollback.
- **Sentinel Vault**: protected recovery images, signed model/runtime packages, known-good system images, snapshots, and repair history.

Fyxa's AI model is an advisory planner in user space. It can interpret diagnostics and propose a typed repair plan. It does not receive unrestricted shell access, arbitrary physical-memory access, direct block-device write access, or kernel privileges. Sentinel Repair independently validates and executes only supported operations.

## 3. Boot and failure flow

1. Firmware starts the StarstruckOS bootloader.
2. The bootloader validates the boot configuration, selected image, recovery image, and applicable signatures.
3. Before launching a normal kernel, it records a pending boot attempt in the protected boot-state store.
4. The kernel reports successful startup only after reaching a defined health checkpoint. Merely transferring control to the kernel is not success.
5. If the success record is not committed, or a panic/watchdog record is available, the next boot classifies the failure.
6. The bootloader offers normal boot, known-good rollback, or Sentinel recovery. After a configurable number of consecutive failed attempts, it can select recovery automatically. The default policy should be conservative and configurable.
7. Sentinel boots a separate minimal recovery kernel/runtime, reads validated crash and boot metadata, and mounts target volumes under restricted access.
8. Sentinel diagnoses the system, presents findings, prepares a repair plan, checks preconditions, and creates or verifies a recovery point.
9. Sentinel Repair executes permitted operations transactionally, verifies the result, and records the outcome.
10. The system reboots to the repaired or previous known-good entry. If verification fails, Sentinel rolls back where possible and remains in recovery.

A recovery loop guard is mandatory. Repeated Sentinel failures must fall back to a known-good recovery slot or prompt for external recovery media rather than endlessly rebooting.

## 4. Kernel panic and crash handoff

A kernel panic cannot safely resume the same kernel. The panic path should do only bounded, best-effort work:

- Stop or park other CPUs when feasible.
- Capture a compact crash record: panic code, CPU identifier, instruction pointer, register subset, kernel build identity, boot identifier, and bounded diagnostic text.
- Avoid allocation, complex locks, general filesystem operations, or AI inference.
- Store the record in a reserved crash area when the platform supports a reliable handoff. The next recovery boot validates it before use.
- Trigger a controlled reset or watchdog path.

A reserved RAM record may survive a warm reset on some platforms, but it is not durable across power loss and must not be treated as persistent storage. Durable crash history requires a later, carefully designed crash journal or storage path that is safe for the relevant failure mode. The panic handler must not attempt arbitrary disk writes.

The bootloader handoff ABI carries a pointer and size for a separately versioned recovery record. All supplied addresses, sizes, flags, and record versions are untrusted until checked. Older boot-info versions remain distinguishable; the kernel must reject unsupported versions safely.

## 5. Recovery operating profiles

RAM is where the recovery runtime resides; CPU and GPU are compute devices. They are separate dimensions, not interchangeable hardware modes.

### Sentinel RAM Rescue

- Loads a small, signed recovery image and minimal runtime into RAM.
- Avoids depending on the installed OS root volume.
- Provides deterministic diagnostics, logs, storage discovery, and a basic repair interface.
- Uses a compact model only when enough verified memory is available.
- Does not assume RAM is healthy: memory tests are limited and must not overwrite data or reserved firmware/kernel regions.
- If installed storage is unavailable, supports external recovery media where the boot platform allows it.

### Sentinel CPU

- Mandatory baseline inference path for supported systems.
- Does not require GPU initialization or a vendor graphics/compute driver.
- Uses a small, signed, resource-bounded Fyxa model or deterministic rules when inference is unavailable.
- Must remain usable when the GPU is missing, disabled, implicated in the failure, or unsupported.

### Sentinel GPU

- Optional acceleration path, never a recovery prerequisite.
- Starts only after hardware identification and a minimal trusted driver/runtime validation.
- Is disabled if the GPU, driver, or recent GPU-related update is implicated in the failure.
- Falls back to CPU or deterministic diagnostics on initialization errors, timeouts, resource exhaustion, or device reset.
- Must not delay recovery boot indefinitely while probing hardware.

If no model can run, Sentinel still performs deterministic diagnostics and supported repairs. The system must not depend on AI inference to boot or recover.

## 6. Diagnostics and classification

Sentinel should correlate multiple independent signals rather than infer a root cause from one log line.

Initial diagnostic domains:

- Boot image missing, malformed, unsigned, or inconsistent with its manifest.
- Repeated boot failures and failed health checkpoints.
- Kernel panic and watchdog crash records.
- Failed or incomplete system updates.
- Driver load failures and recent driver changes.
- Filesystem mount and integrity errors.
- System-file hash mismatches against signed manifests.
- Service startup failures and invalid service configuration.
- Storage health indicators exposed by supported devices.
- Memory errors reported by platform-supported diagnostics.
- Recovery image, model package, or boot-state metadata integrity.

Every finding should include evidence, confidence, affected component, and whether the conclusion is confirmed or only suspected. A model-generated explanation is not evidence by itself.

## 7. Repair policy and autonomy

Repairs are typed operations with explicit preconditions, bounded scope, expected postconditions, and a verification method. The model proposes plans; the policy engine authorizes them; the deterministic executor applies them.

### Automatically permitted when preconditions pass

- Select a previously verified known-good kernel or boot entry.
- Roll back a failed update using a verified rollback point.
- Restore a system configuration file from a verified copy.
- Disable an optional service that is repeatedly preventing startup.
- Rebuild disposable caches and generated metadata.
- Revert a driver package to a verified previous version.

### Protected operations

Filesystem metadata repair, system-driver replacement, partition-adjacent changes, and broader system rollback require a verified backup or recovery point, exclusive or otherwise safe volume access, an explicit operation plan, and post-repair validation. If those preconditions cannot be established, Sentinel must stop and explain why.

### Never autonomous

- Formatting or repartitioning storage.
- Deleting user files or user profiles.
- Reinstalling the operating system.
- Rewriting firmware, UEFI NVRAM boot order, Secure Boot keys, or trust databases.
- Disabling Secure Boot or bypassing signature verification.
- Overwriting an unknown disk or modifying an unrelated operating system.
- Executing arbitrary shell commands or model-generated scripts.

Irreversible or user-data-affecting operations require explicit user authorization and a clear description of consequences. An inability to create a safe recovery point is a reason to refuse the repair, not to skip the safeguard.

## 8. Transactions, rollback, and Sentinel Vault

- Keep at least one independently verified recovery image separate from the active system image.
- Use A/B or equivalent atomic update slots where the filesystem and storage design permit.
- Do not replace the last known-good image until the new image passes signature, integrity, and boot-health checks.
- Record every repair in an append-only or tamper-evident journal where practical.
- Journal operation identity, target, preconditions, backup reference, start/end state, verification result, and rollback result. Avoid storing secrets or unnecessary user content.
- Make operations idempotent where possible so interrupted recovery can safely resume or roll back.
- Use checksums for accidental corruption detection and cryptographic signatures for authenticity. A checksum alone does not establish trust.
- Keep recovery images and boot-state metadata protected from ordinary OS updates and untrusted user-space processes.
- Verify Sentinel updates independently before activation and retain a previous known-good recovery slot.

The first implementation may define these contracts before a production snapshot-capable filesystem exists. Documentation must not claim snapshots or atomic rollback are implemented until the storage layer actually provides them.

## 9. Boot-state record and attempt tracking

Boot-attempt tracking must survive ordinary resets without relying exclusively on firmware NVRAM. The planned store is a small, versioned, checksummed, dual-slot record on a dedicated protected boot/recovery metadata area. Updates use sequence numbers and atomic commit semantics supported by the storage layer.

The state machine distinguishes at least:

- Attempt started.
- Kernel health checkpoint committed.
- Boot failed or watchdog expired.
- Panic record available.
- Recovery started.
- Repair committed and verified.
- Repair rolled back or abandoned.

The bootloader must tolerate missing, stale, corrupt, or incompatible state records by using conservative defaults. It must never interpret a partially written record as a successful boot. The exact storage format and write guarantees must be specified before implementing writes.

## 10. Trust, isolation, and network policy

- Secure Boot-compatible signature verification is the intended trust chain for the bootloader, recovery kernel, Sentinel runtime, and model packages.
- Do not bypass Secure Boot to make recovery easier.
- Recovery images and model files are data inputs and must be authenticated, size-bounded, and version-checked.
- Keep the recovery kernel small and its driver set minimal.
- Mount target system volumes read-only for diagnosis; remount writable only for an authorized repair transaction.
- Keep AI inference in unprivileged recovery user space.
- Expose only narrow, typed repair APIs to the AI planner.
- Network access is optional and off by default during core recovery. If enabled by the user or policy, use authenticated sources, signed packages, strict timeouts, and no automatic remote command execution.
- Do not upload crash dumps or personal files by default. Any diagnostic sharing requires explicit consent and data minimization.

## 11. Performance and resource budgeting

- Recovery must have a deterministic no-model path.
- CPU inference is the compatibility baseline; GPU inference is opportunistic.
- Model selection is based on detected available memory, CPU capabilities, GPU capability, thermal state, and a fixed resource budget.
- Recovery must reserve memory for the kernel, storage buffers, logs, and repair operations before allocating model memory.
- Model loading and inference must be cancellable and bounded by time, memory, and output size.
- GPU failure must not block CPU fallback.
- The normal boot path must not load Fyxa models or initialize AI services.
- Benchmark recovery startup, diagnosis latency, peak memory, and repair verification separately from normal OS performance.

## 12. User experience

The emergency interface should explain what failed, what Sentinel knows, what it does not know, and what it proposes to do.

- Show a concise diagnosis and stable error code.
- Distinguish confirmed facts from suspected causes.
- Explain the target and impact of each repair.
- Show whether a verified rollback point exists.
- Display progress and preserve logs across recovery restarts.
- Offer normal boot, known-good boot, recovery, and external-media options where available.
- Provide a safe stop path. Never trap the user in an automatic repair loop.
- Do not expose a general-purpose privileged shell as the default interface.

## 13. Implementation milestones

1. **Architecture and ABI**: define recovery modes, boot reasons, versioned recovery handoff, safety policy, and state machine.
2. **Boot-state contract**: design and test dual-slot attempt records, checksums, sequence handling, and health confirmation.
3. **Recovery image boot**: build a minimal independently bootable recovery kernel/runtime under QEMU/OVMF.
4. **Crash handoff**: implement bounded panic records and controlled reset behavior, with explicit warm-reset limitations.
5. **Deterministic diagnostics**: boot logs, image validation, failed-attempt classification, and read-only filesystem inspection.
6. **Repair executor**: typed allowlist, preconditions, transaction journal, backups, postconditions, and rollback tests.
7. **Fyxa CPU profile**: integrate a small signed model behind the planner API; deterministic recovery remains available.
8. **Fyxa GPU profile**: optional acceleration with device validation and reliable CPU fallback.
9. **Vault and update integration**: protected recovery slots, verified manifests, A/B updates, and rollback.
10. **Hardware expansion**: external media, broader storage drivers, platform diagnostics, and published compatibility matrix.

Each milestone must have independent tests. A design document or ABI test is not a working recovery environment. QEMU success is not real-hardware validation.
