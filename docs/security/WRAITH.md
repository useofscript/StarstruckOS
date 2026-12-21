# Fyxa WRAITH: built-in malware protection

**Status:** design only, written 2026-12-15 against `main` at `d709e3c`. Nothing in this document is implemented unless it says "done".
**Owner area:** security and recovery. The look of every screen belongs to the Desktop area (§9). How often updates are checked belongs to update settings (§5.4).
**Builds on:** [THREAT_MODEL.md](THREAT_MODEL.md), [SECURITY_DESIGN.md](SECURITY_DESIGN.md), [UPDATE_MANIFEST.md](UPDATE_MANIFEST.md), [FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md) §6, [package-management.md](../architecture/package-management.md), [privacy.md](../architecture/privacy.md), [rust-first-performance.md](../architecture/rust-first-performance.md).

**Fyxa WRAITH** (Watchful Realtime Analysis and Integrity Threat Hunter) is the built-in antivirus. This document calls it **WRAITH** for short. The product name is kept in one constant, `PRODUCT_NAME` in `rust/wraith/src/lib.rs`, so it can be changed in one place; Desktop should take it from there.

The name is branding only. WRAITH is its own service with its own rules (§3.1); it does **not** give the Fyxa assistant any extra power. Fyxa the assistant may still only read WRAITH's status and suggest actions (§7.1).

WRAITH is the part of StarstruckOS that checks programs before they start, scans files for known malware, and keeps anything it catches in quarantine until the owner decides what to do with it. It plays the role Windows Security (Defender) plays on Windows, with two big differences: **it never talks to the network**, and **it is a second line of defence, not the first**.

## 1. Principles

1. **Fully on the device.** No cloud lookups, no reputation service, no sample uploads, no telemetry, ever. Nothing about a scan, a file, or a detection leaves the machine. (Windows Defender sends file hashes and samples to Microsoft by default; WRAITH never does.)
2. **Isolation first, WRAITH second.** Most protection comes from things that also stop malware nobody has seen yet: signed packages, per-app permissions, no ambient access to user files (SECURITY_DESIGN §2). A list of known-bad files can only catch known-bad files. WRAITH is honest about that.
3. **Trust comes from signatures.** WRAITH's definitions arrive through the existing signed update path (§5). WRAITH has no download code and no trust root of its own.
4. **Reversible by default.** WRAITH moves files to quarantine; it never deletes them on its own. Restoring is always possible.
5. **Light.** Near-zero cost when idle, no hashing of trusted programs at every launch, scans at the lowest priority (§8).
6. **Nothing can switch it off quietly.** Apps cannot, Fyxa cannot, and pausing it needs the owner's password (§7).
7. **Fail closed, explain clearly.** If WRAITH cannot decide, a program from outside the system is not started, and the screen says why and what the owner can do.

## 2. What WRAITH protects against

Mapped to [THREAT_MODEL.md](THREAT_MODEL.md):

| Threat | Adversary | What WRAITH does |
|---|---|---|
| A known malicious program is downloaded or copied in (USB stick, archive, email attachment) and the owner starts it | A1, A2 | Launch check blocks it before any of its code runs; quarantines it on an exact match |
| A known malicious file sits in the owner's folders (not started yet) | A2 | On-demand and scheduled scans find it |
| A trusted package is later found to be malicious (publisher compromised) | A10, A5 | The definitions' hash list revokes it by hash; the launch check blocks it even though it is signed |
| An unsigned program from outside is started by mistake | A1 | Launch check asks before the first run, like Windows SmartScreen |
| Malware or a prompt-injected Fyxa plan tries to turn WRAITH off or allow-list itself | A1, A3 | Only the owner, with the password, on the trusted path (§7) |
| A crafted file attacks the scanner itself | A2 | Scanner is bounded, allocation-free, fuzz-tested, and runs in its own process with read-only access (§3.3) |
| Old definitions are replayed to hide a newer detection | A5 | Definitions version may only go up (§5.3) |

Out of scope, and covered elsewhere: kernel exploits (isolation, SMEP/SMAP), tampering with system files (signed boot and update slots), brand-new malware with no known pattern (permissions and sandboxing), malicious firmware (A8).

## 3. How it works

### 3.1 Parts

| Part | Runs as | Can do |
|---|---|---|
| **WRAITH service** | Its own system identity, user space | Holds the definitions, answers launch checks, keeps the allow-list and the quarantine. Moves files into and out of quarantine through typed broker operations. No network. |
| **Scanner worker** | Separate, short-lived process | Reads files through read-only handles the service passes to it and returns verdicts. No write access, no network, no other handles. If a crafted file breaks it, it breaks alone. |
| **WRAITH library** (`rust/wraith`) | Linked into both | Pure logic: definitions parsing, hash lookup, pattern matching, the launch decision, quarantine records. `no_std`, no allocation, host-tested. |

### 3.2 Launch check (checking apps when they start)

Before the process loader maps any program (native ELF, or a Windows PE once P7 exists), it asks the WRAITH service for a verdict, passing a handle to the file and what Storage knows about it. The verdict depends on where the file came from:

| Origin | Check | Normal result |
|---|---|---|
| **Base system** (read-only system slot, checked at boot) | Hash list only, using the hash recorded in the signed slot; no re-hashing | Run |
| **Signed package** installed through `spm` / App Store | Hash list only, using the hash recorded at install | Run |
| **Owner's own build** (created on this machine, never marked as from outside) | Hash list + pattern scan | Run |
| **From outside** (downloaded, copied from removable media or another machine; Storage keeps this mark, like Windows' "Mark of the Web") | Hash list + pattern scan, then the owner is asked once | Ask |

Then:

- **Exact hash match** on a definition marked high confidence → **block** and **move to quarantine**, notify the owner.
- **Pattern match**, or a hash match not marked high confidence → **block** and ask the owner: quarantine (default button) or leave it.
- **From outside, no match** → ask: *Don't run* (default) / *Run once* / *Always allow this file*. "Always allow" stores the file's SHA-256 in the allow-list, so a changed file loses its allowance. It needs the owner's password.
- **On the allow-list** → run, **unless** a detection matches it, so a later definition update still catches a file the owner once allowed. The one exception is a file the owner restored or allowed *despite* a named detection, with the password: that one detection no longer blocks it, but any other detection still does.
- **Protection paused or off** → detections are not applied, but the first-run question for files from outside still is, because it is a consent step, not a detection. That question is its own setting, *Check apps and files* ([WRAITH_PROTECTIONS.md](WRAITH_PROTECTIONS.md) §4).
- **A check the file's origin needs did not run** (for example the file could not be read) → not started, except base-system programs, which were checked at boot.
- **WRAITH service not running or not answering within 2 s** → base system and signed packages run; anything else is not started, with the message "Fyxa WRAITH isn't running, so this app was not started."

Verdicts for files that are not from outside are cached by file identity and Storage's change counter, so a program is hashed once, not at every start.

### 3.3 Scanning

- **Quick scan:** Downloads, Desktop, the owner's app folders, startup items, and removable drives that are plugged in. Target: under 2 minutes on the reference machine with typical home folders.
- **Full scan:** every file the owner can reach, at the lowest CPU and disk priority.
- **Custom scan:** one folder or drive the owner picks.
- **Scheduled:** a quick scan once a week while the machine is idle and on mains power (default on; owner can change the day or turn it off).
- **New downloads:** later, once Storage can notify about new files (§10).

What a scan reads: the file's bytes in fixed 64 KiB pieces, once. It computes SHA-256 for the hash list and runs the pattern matcher over the same bytes. Files larger than 256 MiB are hashed in full, but patterns are checked in their first 256 MiB only (no pattern may end past that point, §4), so big files cost no more than 256 MiB of matching. **Archives are not unpacked in v1:** an unpacker is a large attack surface. WRAITH scans an archive's raw bytes and checks files again when they are extracted and when they are started.

### 3.4 Detection names

Every definition carries a family name such as `Trojan.Downloader.Example`. Names are plain ASCII, shown as-is, never translated or interpreted.

## 4. Definitions file format (v1)

One file, `wraith.defs`, read-only, memory-mapped so its pages are shared and can be dropped by the kernel under memory pressure. All integers little-endian, parsed byte by byte, like the boot and update manifests.

| Part | Contents |
|---|---|
| **Header**, 64 bytes | magic `SSWD`, format version 1, header size, definitions version (64-bit, only goes up), issue time, counts and offsets of the three tables, total size; reserved bytes must be zero |
| **Hash table**, 40-byte records | SHA-256 (32 bytes), name index, flags (bit 0: high confidence). Sorted strictly ascending by hash, so lookup is a binary search with no copying and no allocation |
| **Pattern table**, 80-byte records | name index, flags, file kind (any, ELF, PE, script), anchor (anywhere, or at a fixed offset from the start), offset, length 4 to 64, the bytes (unused bytes zero). Sorted by anchor, then first byte, so the matcher can jump to the patterns that start with the byte it is looking at |
| **Name table**, 48-byte records | printable ASCII family names, NUL-padded |

Limits: at most 262,144 hashes, 4,096 patterns, 65,536 names, 16 MiB in total. Anything malformed (bad magic or version, sizes that do not add up, tables overlapping or outside the file, unsorted or duplicate hashes, name indexes out of range, pattern lengths out of range, non-zero reserved bytes) is refused as a whole. A refused file never half-loads.

**Why SHA-256 for the hash list:** public malware hash lists use SHA-256, so the format can hold entries from them later without converting. Monocypher (CRYPTO_DECISION.md) has SHA-512 and BLAKE2b but not SHA-256, so WRAITH uses RustCrypto `sha2` (CRYPTO_DECISION.md, "SHA-256 for Fyxa WRAITH") through `rust/wraith/src/sha256.rs`. The scan code takes its hasher from the caller, so tests and other callers can still pass their own.

## 5. Definitions updates

### 5.1 Delivery

- **v1:** `wraith.defs` is an ordinary file (role `SYSTEM`) inside the signed base-system update bundle. The update manifest's Ed25519 signature and per-file SHA-512 (UPDATE_MANIFEST.md) already prove it came from the project and was not changed, and the updater checks all of that before writing anything. WRAITH adds **no** network code, **no** new key, and **no** new download path. Updates from a USB stick work the same way, so offline machines get definitions too.
- **Between releases:** a small **definitions-only bundle** (update manifest kind 1), so definitions can be updated without a full system update. It reuses the same manifest format, keys and checks, and holds only `wraith.defs` (role 5). Its signed version must equal the version inside the file and be higher than the newest definitions already accepted. **Done** Dec 21, 2026: [UPDATE_MANIFEST.md](UPDATE_MANIFEST.md), made with `starstruck-boot-sign pack-definitions`.
- In a full release, `wraith.defs` now has its own role (5) instead of plain `SYSTEM`, so WRAITH finds it by role.
- **Install media** carry the definitions of their release, so WRAITH works from the first boot.

### 5.2 Loading

When the service starts, or a new slot becomes active, WRAITH maps `wraith.defs` from the read-only system slot and checks its structure (§4). If the check fails, WRAITH keeps using the last definitions that loaded and shows "Protection definitions are damaged" with a link to recovery. It never runs with no definitions without saying so.

### 5.3 No going back

WRAITH stores the highest definitions version it has accepted, and a copy of that definitions file, in its protected state area. A file with a lower version is refused, even though it is signed, so old definitions cannot be replayed to hide a newer detection. If the system is rolled back to the previous slot, that slot's older definitions are refused and WRAITH keeps using its stored copy of the newer ones.

In code (`rust/wraith/src/loading.rs`): `choose_at_start` takes the running release's file, the stored copy and the stored highest version, and returns which file to use, whether to save the release's file as the new copy, and what the screen should say (nothing, "kept newer definitions after a roll back", one copy damaged, or no usable definitions). It only uses files that pass the whole-file check and are at or above the highest version, so a lost copy never lowers the floor. `accept_update` repeats the update checker's rules for a definitions-only update (whole-file check, version equals the signed one, newer than the floor) so WRAITH never depends on another component for its own floor. `age` reports definitions older than 30 days.

### 5.4 Not owned here

How often the system looks for updates, whether it downloads on its own, and on which networks are **update settings** decisions. WRAITH only reports how old its definitions are, and says so on its screen after 30 days, matching the offline reminder from first-boot setup.

### 5.5 Where definitions come from

At first the project writes its own definitions. Importing entries from public malware feeds is possible later because of the SHA-256 choice, but every such feed has its own licence and terms, so none is added without the owner (Script) deciding first.

## 6. Quarantine and restore

- **Quarantine** moves a file into a WRAITH-owned area that apps cannot read and nothing can execute. The file is stored with a record: original location, size, SHA-256, detection name, definitions version, time, and which user owned it. The bytes are XOR-masked with a fixed key so other scanners and indexers do not trip over them; this is not encryption and does not claim to be.
- **Restore** puts the file back where it was (or, if that name is taken, next to it with a new name) and needs the owner's confirmation. Restoring a file that matched an exact high-confidence hash also needs the password and adds the file to the allow-list *despite that detection*, so that detection does not quarantine it again. A different detection still would.
- **Delete** removes a quarantined file for good. Only the owner does this, after a confirmation.
- **Never automatic:** WRAITH never deletes a file on its own and never empties the quarantine by age. If the quarantine area is full, WRAITH still blocks the program from starting and tells the owner, but leaves the file where it is.
- Every quarantine, restore, delete, allow-list change and pause goes into the audit log (SECURITY_DESIGN §6.4): what, which file name, which detection, when, who. Never file contents.

## 7. Turning it off, and who may change what

| Action | Who | Needs |
|---|---|---|
| See status, history, quarantine list | Owner; Fyxa with *Read system health* | Nothing extra |
| Start a scan | Owner | Nothing |
| Start a scan suggested by Fyxa | Owner | One tap to confirm (Fyxa only suggests) |
| Quarantine a file | WRAITH on an exact high-confidence match; otherwise owner | Owner confirmation |
| Restore, delete, allow-list a file | Owner only | Confirmation; password for allow-list and for restoring an exact match |
| Pause protection | Owner only | Password. Choices: 1 hour, or until restart. Comes back on its own. |
| Turn launch checks off for good | Owner only | Password; a permanent warning stays in the status area |
| Any of the above by an app | Nobody | Not offered; there is no app API that changes WRAITH |

### 7.1 Fyxa

Fyxa's rule is "Reading is free. Acting is not." (FIRST_BOOT_SETUP §6). With *Read system health* turned on, Fyxa may read:

- WRAITH's status (on, paused, off), definitions version and age, last scan time and result counts;
- the list of detections and quarantined items: detection name, **file name only**, action taken, time. Full paths only for folders the owner has shared with Fyxa.

Fyxa may **not** read the contents of any scanned or quarantined file, and gets no handle to the quarantine area.

Fyxa may **suggest** "run a quick scan" or "quarantine this file". Each suggestion is a step the owner confirms. Restore, delete, allow-list, pause and turn off are **not** Fyxa operations at all, so no prompt injection can make Fyxa propose them. When the typed repair list in `rust/kernel/src/fyxa_grants.rs` grows WRAITH operations, they are `WRAITHQuickScan` (Confirm) and `WRAITHQuarantine` (Confirm) only.

## 8. Staying light

| Measure | Target on the reference machine (checked once the service exists) |
|---|---|
| WRAITH service private RAM when idle | at most 1 MiB, plus mapped definitions (shared, evictable) |
| Launch check, base system or signed package | under 1 ms (no hashing; hash list lookup only) |
| Launch check, outside file of 8 MiB | under 50 ms, then cached |
| Scanner memory | one 64 KiB buffer, a 63-byte overlap, fixed tables; no heap growth with file size |
| Scan priority | lowest CPU and disk priority; scheduled scans only when idle and on mains power |
| Pattern matching | one pass per byte, an 8 KiB filter of every pattern's first two bytes, and a jump table of 257 entries into the sorted pattern table. Measured (Dec 15, development container, one core): 81 MiB/s on random data against 4,096 random patterns, 448 MiB/s on all-zero data |

No background process wakes up when nothing is happening: no polling, no timers except the weekly scan.

## 9. Screen: "Protection" (for Desktop)

Desktop builds this in its glass style. Content and behaviour only:

- **App icon:** `fyxa-wraith` in `usr/share/icons/hicolor/` (SVG plus 16, 32, 48, 256 and 512 px PNGs); sources and notes in `usr/share/icons/src/fyxa-wraith/`.

- **Status card:** one of *You're protected*, *Needs attention* (with the reason, such as old definitions or a detection waiting for a decision), or *Protection is paused/off* (with a *Turn back on* button). Below it: definitions date and version, last scan time and result.
- **Scan:** *Quick scan*, *Full scan*, *Scan a folder or drive*. While a scan runs: progress, files checked, *Cancel*. Scans keep running if the window is closed.
- **Quarantine:** list of items with file name, detection name, date. Each has *Restore* and *Delete*; restoring an exact match warns clearly first.
- **Allowed files:** list with file name and date allowed; *Remove*.
- **Protection settings:** the five protections, their texts and the "Are you sure?" warnings are in [WRAITH_PROTECTIONS.md](WRAITH_PROTECTIONS.md) §6.
- **Options:** *Weekly quick scan* (on, with day), *Scan when on battery* (off).
- **Notifications:** "*name* was blocked because it matches *detection*. It's in quarantine." with *Details*. Never more than one notification per scan; the rest are in the list.
- **First run of an outside program:** "This app isn't from a publisher StarstruckOS knows. Only run it if you trust where it came from." Buttons: *Don't run* (default), *Run once*, *Always allow this file* (asks for the password). Shown on the trusted path so apps cannot fake or click it.

Interface the screen needs from the WRAITH service (typed IPC, the caller's identity stamped by the kernel):

| Call | Returns / does |
|---|---|
| `status()` | mode, definitions version and date, last scan summary, items needing attention |
| `scan_start(kind, target)` / `scan_cancel()` / `scan_progress()` | start, stop, progress (files checked, current file name, found count) |
| `quarantine_list()` | items as above |
| `quarantine_restore(id, auth)` / `quarantine_delete(id, auth)` | needs a trusted-path confirmation token; password token where §7 says so |
| `allowed_list()` / `allowed_remove(id)` | |
| `set_option(option, value, auth)` | loosening options need the password token |
| `pause(duration, auth)` / `resume()` | resume needs no password |
| `prompt_launch(...)` | used by the trusted-path launch prompt only |

## 10. What WRAITH needs from other areas

| Area | What |
|---|---|
| Kernel core / processes (P3) | A **launch hook**: the process loader asks WRAITH for a verdict, with a file handle, before mapping a program, and waits with a 2 s limit. A system identity for WRAITH with read-only access to all files, granted as handles. Lowest CPU priority class for the scanner. The trusted path for prompts (SECURITY_DESIGN §2.6). |
| Storage (P1) | A per-file **"from outside" mark** that survives copies within the machine and that apps cannot remove; a per-file **change counter** for verdict caching; the recorded hash of system-slot and package files; a **WRAITH-owned quarantine area** that is not executable and not readable by apps; a small protected state area for the highest definitions version, a copy of that definitions file (up to 16 MiB), and the allow-list. Later: change notifications for Downloads and removable-media mount events. |
| Drivers | Nothing now. Later: removable-drive arrival events for "scan this drive?". |
| Desktop | The Protection screen and the launch prompt (§9). |
| Packages (`spm`) | Record each installed file's SHA-256 at install time so the launch check does not re-hash signed packages. |
| Update settings | Nothing beyond delivering bundles; WRAITH reports definitions age. |

## 11. Build order

Unwanted app blocking, behavior monitoring, download checks and the protection settings have their own plan and build order: [WRAITH_PROTECTIONS.md](WRAITH_PROTECTIONS.md) §7.

Each step is a small PR with host tests; steps 1 to 4 need nothing from other areas.

1. This document. **Done.**
2. `rust/wraith`: definitions format and checker, and the hash-list lookup (`make test-wraith`). **Done** (`rust/wraith/src/definitions.rs`).
3. Streaming pattern matcher with the chunk overlap, fuzz-style tests with random and crafted input. **Done** (`rust/wraith/src/matcher.rs`).
4. Launch decision (pure logic over origin, signature, hash and pattern results, allow-list, mode). **Done** (`rust/wraith/src/launch.rs`).
4a. Quarantine record format and masking. **Done** (`rust/wraith/src/quarantine.rs`).
5. Whole-file scan function (hash + patterns in one pass) over a caller's reader, with the SHA-256 implementation passed in by the caller. **Done** (`rust/wraith/src/scan.rs`).
5a. SHA-256 library decision added to CRYPTO_DECISION.md. **Done** (RustCrypto `sha2`, `rust/wraith/src/sha256.rs`).
6. Definitions-only update bundle kind. **Done** (update manifest kind 1, `pack-definitions`).
6a. Loading rule from §5.2 to §5.4 as tested logic: accept a new file only if it is newer, keep the stored copy after a roll back, report damage and age. **Done** (`rust/wraith/src/loading.rs`).
7. The WRAITH service and scanner worker, once processes, IPC, the broker and Storage exist.
