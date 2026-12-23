# First-Boot Setup Design

**Status:** design only, written 2026-12-14 against `main` at `8fd3e6b`. Nothing in this document is implemented.
**Owner area:** security and recovery. The look of every screen belongs to the Desktop area (§10).
**Builds on:** [SECURITY_DESIGN.md](SECURITY_DESIGN.md), [THREAT_MODEL.md](THREAT_MODEL.md), [privacy.md](../architecture/privacy.md), [privilege-management.md](../architecture/privilege-management.md), [fyxa.md](../architecture/fyxa.md), [fyxa-sentinel.md](../architecture/fyxa-sentinel.md).

First-boot setup is the short series of screens that runs the first time an installed StarstruckOS starts, before anyone logs in. It creates the owner's local account and records the owner's choices for language, time, network, privacy, Fyxa, and updates. It is the place where StarstruckOS's privacy promises become concrete settings, so it is designed and tested as a security component, not as decoration.

The installer that copies StarstruckOS onto a disk is out of scope. This document starts at the first boot of a system that is already installed.

## 1. Principles

1. **Works fully offline.** Setup can be finished with no network, no account on any website, and no email address or phone number.
2. **Off means off.** Every setting that can send data off the machine, or that lets Fyxa act, starts turned off. No box is ticked in advance.
3. **Anonymous by default.** Setup creates no device ID, install ID, advertising ID, or hardware inventory, and asks for no real name.
4. **Fair choices.** "Turn on" and "Not now" are equal buttons with equal size and weight. There is no "recommended" label on any data-sharing option, no repeated asking, and no screen that cannot be skipped except the account and the review.
5. **Every choice can be changed later** in Settings, and setup says where.
6. **Nothing half-applied.** Choices are held in memory and written in one transaction at the end (§5). Power loss before that leaves the machine as if setup never started.
7. **Light on memory.** Setup is one small program that exits before the desktop starts (§8).
8. **Fyxa: "Reading is free. Acting is not."** Fyxa may read system health once the owner turns it on. Any change to the system needs the owner's approval through the deterministic executor, never through Fyxa itself (§6).

## 2. When setup runs

The loader and kernel start a **setup session** instead of the login screen when all of these hold:

- the **setup-state record** (§5.1) is missing or says `NOT_STARTED` or `IN_PROGRESS`, and
- the account database has **no human account**.

If either condition fails, setup does not run. In particular, deleting or corrupting the setup-state record on a machine that already has an account does **not** reopen setup; the system boots to the login screen and logs the inconsistency. This stops anyone from using setup to create a second administrator (§7, threat S1).

If the record says `COMPLETE` but no human account exists (the account database was lost or damaged), setup does not reopen either. The system offers Sentinel recovery and explains what it found, because silently rerunning setup would hide the damage.

**Live mode.** Setup never runs when StarstruckOS started from the live disc or USB stick ("Try it now"). It belongs to an installed system: the installer restarts into the installed copy, and setup runs there. In live mode the kernel checks the live flag (`starstruck_live_mode()`, set by Kernel core before drivers start) first, reads no setup record or account name, saves nothing, and logs `STARSTRUCKOS: live mode: first-boot setup skipped; it runs after installing`. `make test-iso` checks for that line.

The setup session runs as a dedicated, non-interactive system identity (`setup`), never as UID 0. It holds handles for exactly the typed broker operations it needs (`account.create_first`, `settings.write_initial`, `fyxa.grant_initial`, `setup.commit`) and nothing else. Those operations are refused once the setup-state record says `COMPLETE`.

On the first boot after installation the new system slot is in **trial** state (SECURITY_DESIGN §5.3). The health checkpoint for that boot is "the setup session's first screen is drawn and accepting input", not "setup finished", because the owner may leave setup open for hours.

## 3. Screens and their order

Screens are described by content and behaviour only. Layout, colours, glass effects, icons, and wording style are **open for Desktop**. Every screen has Back (except the first) and Next. Optional screens also have Skip, which keeps the defaults shown.

| # | Screen | Required? | Contents |
|---|---|---|---|
| 1 | Welcome and language | Yes | Display language; keyboard layout with a test field; accessibility options available from the first second (larger text, high contrast, screen reader once one exists), reachable by a documented key combination |
| 2 | Region and time | Skippable | Region (date, number, and measurement formats), time zone picked from a list, clock set by hand. Network time sync is offered here and is off |
| 3 | Network | Skippable | "Stay offline" and "Connect to a network" as equal choices. Interfaces stay down until the owner chooses to connect (§7, S5). Finishing setup never needs a connection |
| 4 | Your account | Yes | Display name (any text, a nickname is fine), user name (suggested from the display name, editable), password and confirmation. Optional local recovery code (§4.2). Nothing is sent anywhere |
| 5 | Privacy | Skippable | One list of every feature that can reach the network or keep extra history, each with a plain sentence on what it sends and to whom, all off (§4) |
| 6 | Fyxa | Skippable | What Fyxa is and its rule ("Reading is free. Acting is not."), "Turn on Fyxa" and "Not now" as equal choices; when turned on, the permission levels in §6.2 with their defaults |
| 7 | Updates and recovery | Skippable | Whether to check for updates and whether to install them automatically (both off); a recovery point before every update (on); a short note that Sentinel recovery is always available and works offline; the boot-verification status (Secure Boot on or off, shown as a fact, never changed by setup) |
| 8 | Review | Yes | Every choice on one screen, grouped as above, each with a Change link back to its screen. Finish commits everything (§5) |

After Finish, setup exits, its memory is freed, and the normal login screen appears with the new account.

Back keeps what was entered. A password survives Back only within the account screen; leaving that screen clears it from memory and asks again.

**On screen now (Dec 21, 2026), in memory only.** `kernel/x86_64/setup_screen.c` draws the eight screens full screen before the desktop and sends every Back, Next, Skip, Change and Finish through the Rust flow (`rust/kernel/src/setup_ffi.rs`); names are checked by `account_names.rs`. There is no preset account: the start menu shows the display name chosen here. Because there is no saved setup record, account store or privileged broker yet, every boot is a first boot: the choices go straight to the running Settings and Updates pages and setup runs again next boot. The account and the other choices last until restart; with a user data disk the desktop already saves the Privacy switches (#331), so setup starts from the saved ones and those stay. The screens say which. The password is checked (at least 4 characters, typed twice) and then wiped; since there is no sign-in screen or account store yet, nothing is kept but the fact that one was set (Argon2id hashing comes with the account store). Language and keyboard are fixed (English, US), the network screen offers only "Stay offline" (no network drivers), the recovery code and accessibility options are not offered yet, and the computer name stays `starstruck`. The look is plain on purpose; the Desktop area owns the glass style.

Implemented (pure logic, no drawing) in `rust/kernel/src/setup_flow.rs`. The details it settles: Next moves on only when the screen's own checks pass; Skip puts that screen back to its defaults; leaving the account screen forwards hashes the typed password and wipes the typed copy, and leaving it backwards wipes it without hashing, so only the hash ever exists outside that screen (going back to the account screen later keeps the hash and needs no new password unless the owner types one); a Change link from Review returns to Review on Next or Skip, while Back cancels that and walks normally; Finish needs Welcome and Account completed and the password hashed; the in-progress record is written once, on the first input; nothing is accepted after Finish. A test drives 20,000 random action sequences and checks these rules every step.

## 4. Choices and defaults

"Stored in" refers to §5.2. "Change later" names the planned Settings page.

| Choice | Default | Stored in | Change later |
|---|---|---|---|
| Display language | Language of the install media | System settings | Settings › Language |
| Keyboard layout | Matches language | System settings, and per user | Settings › Keyboard |
| Accessibility options | Off unless turned on during setup | Per-user settings (copied to login screen settings) | Settings › Accessibility |
| Region formats | Matches language | Per-user settings | Settings › Region |
| Time zone | UTC until chosen | System settings | Settings › Date and time |
| Network time sync | **Off** | System settings | Settings › Date and time |
| Network connection | **Stay offline** | Network settings (saved network only if the owner connects) | Settings › Network |
| Computer name | `starstruck` (never built from the user or display name, so it does not reveal the owner on a network) | System settings | Settings › About |
| Display name, user name | Owner types them | Account database | Settings › Account |
| Password | Owner types it; required (§4.1) | Account database, as an Argon2id hash only | Settings › Account |
| Local recovery code | **Not created** unless chosen | Account database, as a hash only | Settings › Account |
| Location services | **Off** | Privacy policy | Settings › Privacy |
| Keep local diagnostic history | **Off** (14 days when turned on; local only, never sent anywhere). Changed Dec 21, 2026: no privacy setting defaults to on, even a local one. Sentinel recovery works without it, from the current boot's logs | Privacy policy | Settings › Privacy |
| Send crash reports or diagnostics | **Not offered.** StarstruckOS has no telemetry or crash upload service. Sharing a report is a separate, manual action each time | — | — |
| Check for updates | **Off**, with a local reminder (D1) | Update policy | Settings › Updates |
| Install updates automatically | **Off** | Update policy | Settings › Updates |
| Recovery point before each update | **On** | Update policy | Settings › Updates |
| Fyxa | **Off** | Fyxa grants | Settings › Fyxa |
| Fyxa permission levels | See §6.2 | Fyxa grants | Settings › Fyxa |

The defaults live in `etc/starstruckos/setup-defaults.conf`. `make test-setup-defaults` (part of `make test`) runs `scripts/check-setup-defaults.py`, which rejects a malformed file, unknown, missing or duplicate keys, and out-of-range values, and fails if any setting that can send data off the machine or let Fyxa act defaults to on. The list of settings that must stay off lives in the checker, not the data file, so turning one on needs a change to the checker too, which a reviewer will see.

Two gaps let the local diagnostic history ship switched on until Dec 21, 2026: the checker had deliberately left that setting off its must-be-off list (this document had it on, as "local only"), and the Settings app keeps its own copy of the defaults in C, which the checker never read. Both are closed: the checker now refuses any on/off setting that is not sorted into exactly one group (must be off, must be on, or only takes effect once Fyxa is turned on), and its `C_MIRRORS` list names every place outside the file that keeps a copy of a default. Each of those copies has a host test (`kernel/tests/setup_defaults_conf.h`, used by the Settings and Updates page tests) that compares it with the file, so a default can't be changed in one place only.

### 4.1 The account

- The first account is the machine's **administrator**: it can ask the broker for elevation (privilege-management.md). Because elevation needs the owner's password, the password is required. Direct root login stays disabled.
- There is no password hint, because a hint is stored in plain text and often gives the password away.
- The password is held in memory only until it is hashed with Argon2id (maintained library, per-account salt), then the buffer is zeroed. It never appears in logs, crash records, or the setup-state record.
- The account is **local and anonymous**: no email, phone number, birth date, or online identity is asked for or stored.
- Name rules (`rust/kernel/src/account_names.rs`, used by the screens for early errors and re-checked by the broker at commit): the **user name** is a lowercase ASCII letter followed by lowercase letters, digits, `_` or `-`, at most 32, not ending in `-`, so Linux tools, archives and Windows file sharing all accept it; system names (`root`, `setup`, `fyxa`, `sentinel`, ...) and Windows device names (`con`, `nul`, `com1`, ...) are reserved. The suggested user name is the first word of the display name, lowercased, letters and digits only (`user` if nothing is left, with `1` added to a reserved name). The **display name** is any text of 1 to 64 characters (256 bytes) without control characters or the Unicode text-direction characters that can disguise text. The **computer name** is a lowercase host-name label of up to 63 characters and must not contain the user name.

### 4.2 Local recovery code (optional)

If the owner forgets the password, an offline machine has no "reset by email". Setup therefore offers, and does not pre-select, a **local recovery code**: a random code shown once for the owner to write down. Only its Argon2id hash is stored. In Sentinel recovery, the code can authorize one operation: setting a new password for that account. It cannot read files and is not a second login. If the owner skips it, a forgotten password can only be fixed by reinstalling (user files stay on disk but, once disk encryption exists, may be unreadable). Setup says this in one plain sentence. See decision D3.

## 5. What is stored and where

### 5.1 Setup-state record

A small, versioned, checksummed record in the protected system store, modelled on the boot-state record in `boot/state/`:

| Field | Purpose |
|---|---|
| magic, format version | Reject unknown formats |
| state | `NOT_STARTED`, `IN_PROGRESS`, `COMPLETE` |
| sequence number | Pick the newer of two copies (dual-slot write, like boot state) |
| settings schema version | Which defaults file the choices were checked against |
| checksum | Catch accidental corruption (not a security check; authority comes from §2's account rule) |

It holds **no personal data**: no names, no time stamps beyond the sequence number, no hardware details.

Implemented (pure logic, no I/O yet) in `rust/kernel/src/setup_state.rs`: the 32-byte little-endian layout, decoding with every field and the CRC-32 checked, encoding, dual-slot selection (the newer valid copy wins; ties prefer slot A, as for boot state), choosing the slot to write next, and the §2 boot decision (`decide`). Host tests cover every field error, every single-bit flip, short and blank buffers, sequence wrap-around, a write torn at every byte, and the full decision table. Wiring it to storage waits for the protected system store.

C interface for the boot code (`rust/kernel/src/setup_ffi.rs`): `starstruck_setup_state_decide` takes the two saved copies as read from disk (null or damaged is fine; they are checked) and whether an account exists, and says whether to run setup, show the login screen, log a record mismatch, or offer recovery; `starstruck_setup_state_next_record` builds the next IN_PROGRESS or COMPLETE record and names the slot to write it to, never the one holding the current record. Where the two copies live on disk is Storage's to define (docs/security/STORAGE_NEEDS.md); once Storage's save and load call is on main, the kernel wires setup to it so setup shows only on the first boot.

**Saved (Dec 22, 2026).** The two copies and the account name live in the user data file through Storage's calls (`kernel/x86_64/user_data_store.h`, docs/architecture/storage.md); this area did not change the disk layout. At desktop start the kernel loads both copies and the name and asks `starstruck_setup_state_decide`:
- Setup finished and a name saved: setup is skipped and the saved name shows on the desktop.
- A name but no finished note (a power cut between the two saves): the account is kept and setup is not shown over it.
- A finished note but no name: setup runs again, and its first screen says why. This stands in for the recovery offer until the recovery environment exists.
- Neither: setup runs.

On Finish the name is saved first and the COMPLETE note last (into the slot `starstruck_setup_state_next_record` names), so the note is the commit point. With no user data disk, or with saving off, the setup screens say beforehand that setup will show again after a restart, and the desktop shows a one-line notice after Finish; a write that fails at Finish gets the same notice. The IN_PROGRESS note is not written yet: it changes no boot decision, and skipping it saves one disk write. The password is still never saved (no account store or sign-in check yet), so after a restart the desktop does not ask for it. `make test-uefi` finishes setup with a test account in one boot and checks that the next boot, and the boot after a repaired cut-off save, skip setup.

### 5.2 Stores written at Finish

| Store | Holds | Who may write it afterwards |
|---|---|---|
| Account database (protected system store) | UID, user name, display name, groups, password hash, optional recovery-code hash | Broker only, `account.*` operations, re-authentication required |
| System settings (protected system store) | Language, keyboard, time zone, time sync, computer name | Broker only, `settings.*` operations |
| Per-user settings (the owner's home) | Region formats, accessibility, per-user keyboard | The owner |
| Privacy policy (protected system store) | Location, diagnostic history retention, any later network-feature switches | Broker only, through the trusted path (§6.3) |
| Update policy (protected system store) | Update check, automatic install, recovery point before update | Broker only |
| Fyxa grants (permission service store) | Fyxa on/off and its levels (§6.2) | Permission service only, through the trusted path; **never Fyxa** |
| Audit log | One `setup.complete` entry listing which settings were set and to what, with no names, no password material, and no network details | Append-only |

File formats and the exact location of the protected system store are **open for Storage**.

### 5.3 Commit

1. On the first input on screen 1, setup writes the setup-state record as `IN_PROGRESS`. Nothing else is written while screens are shown.
2. Finish calls `setup.commit` with the complete set of choices. The broker validates every value against the settings schema (allowed languages, time zones, name lengths and characters, and so on). Setup's own checks are only for showing errors early.
3. The broker writes all stores, flushes, then writes the setup-state record as `COMPLETE` and flushes again. That last write is the commit point.
4. If power is lost before step 3 finishes, the next boot finds `IN_PROGRESS` and no committed account, discards any partly written stores, and starts setup from screen 1.

This needs a multi-record atomic commit from Storage, or at least ordered writes with flush and a single commit record, the same pattern as `storage-write-safety.md`.

## 6. Fyxa

### 6.1 What turning Fyxa on does

- Installs nothing new: the Fyxa service and, where available, a small signed model come on the install media. Setup never downloads a model. If no model is on the media, Fyxa can still be turned on in **rules-only mode** (deterministic diagnostics with explanations), and a model can be added later as an ordinary signed package by the owner.
- Setup shows the model's disk size and the memory it uses while running, and offers a model only if the machine has enough RAM (threshold set by measurement; below it, rules-only mode).
- The Fyxa service runs as its own unprivileged service identity, not as the owner's account and never as UID 0. It starts **on demand** when the owner opens Fyxa or a diagnosis is requested, and unloads its model after an idle period (default 5 minutes), so it does not hold memory in the background. The normal boot path never loads a model (fyxa-sentinel.md §11).
- Fyxa uses **local inference only**. Remote model providers are not offered in setup. If added later, each needs its own opt-in in Settings that names the provider and what is sent (privacy.md).

### 6.2 Permission levels

These map directly onto the authorization levels in SECURITY_DESIGN §6.2. Fyxa never runs a repair itself; it submits a **typed plan** and the deterministic executor checks each step against these grants.

| Permission | What it allows | Default when Fyxa is turned on |
|---|---|---|
| Read system health | CPU, memory, storage, temperatures, boot and service logs, update history | **On** ("reading is free") |
| Read my files | Read files in folders the owner picks | **Off**; granted per folder, never "all files" |
| Suggest fixes | Show a typed repair plan with each step explained | **On** (a suggestion changes nothing) |
| Safe fixes without asking | The Automatic level only: boot the previous known-good slot, roll back a failed update, rebuild caches | **Off**: ask every time |
| Fixes that change settings or services | The Confirm level: restore a system config file, revert a driver, disable a failing service | **Always asks.** Cannot be set to automatic |
| Protected repairs | Filesystem metadata repair, broader rollback | **Always asks and needs the password** |
| Never | Format, repartition, delete user files, reinstall, change Secure Boot keys or firmware | Not available to Fyxa or the executor at all |
| Network for Fyxa | Any network use by Fyxa | **Off**; not offered in setup |
| Help in recovery | Let the local model explain findings in Sentinel recovery (explaining only; it reads, never acts) | **Follows the Fyxa switch**: on when Fyxa is on, and can be turned off on its own (D4). Sentinel's deterministic recovery works either way |

Turning Fyxa off revokes every grant at once, stops the service, and frees its memory. Grants are kept so that turning it back on restores them, unless the owner chooses "forget my Fyxa settings".

### 6.3 Changing permissions later

- Settings › Fyxa shows the same list with the same wording as setup.
- **Tightening** a permission (turning something off) applies at once and needs no password. The permission service closes the matching handles immediately.
- **Loosening** a permission needs the owner's password and happens on the **trusted path** (SECURITY_DESIGN §2.6), a part of the desktop that apps cannot draw over or fake.
- Fyxa holds no handle to the permission store, and "change a permission" is not an operation in the repair allowlist, so no plan, prompt, or model output can widen Fyxa's own access (threat S3).
- Settings › Fyxa › History lists what Fyxa read (by category and time, not contents) and every plan it suggested, with what the owner approved and what the executor did. This is the audit trail from fyxa.md, kept locally and covered by the diagnostic-history retention setting; executed repairs are also in the repair journal (SECURITY_DESIGN §6.4).

Implemented (pure logic, no I/O yet) in `rust/kernel/src/fyxa_grants.rs`: the grants as a typed structure with the defaults from `setup-defaults.conf`; a grant change is classed as tightening or loosening by comparing the stored grants before and after, so a change that adds any access (including "forget my Fyxa settings" when it turns a default back on) needs the password on the trusted path; any change requested by Fyxa itself is refused, even a tightening; folder grants are per folder, at most 16, by opaque folder id, never by path. The executor's per-step check refuses Never-level operations and unknown operation codes outright, refuses Fyxa plans while Fyxa or "Suggest fixes" is off, always asks for Confirm-level steps, and asks for the password for Protected-level steps when an account exists. A test tries every combination of Fyxa's switches and shows that none lets a Fyxa plan run a Confirm, Protected or Never step without the owner.

## 7. Threat model links

Setup adds one trust boundary to THREAT_MODEL.md §4:

- **B9 Setup session → privileged broker.** The setup session can create the first account and write the initial settings. The broker treats every value from setup as untrusted input and accepts these operations only while no human account exists and the setup-state record is not `COMPLETE`.

| ID | Threat | Mitigation |
|---|---|---|
| S1 | Someone resets setup to create a new administrator on a used machine | Setup needs both "no human account" and a not-`COMPLETE` record (§2); first-account operations are refused otherwise. An attacker who can rewrite the disk offline can still do this until disk encryption exists (A6, THREAT_MODEL §7) |
| S2 | Malformed setup input (very long names, control characters, invalid time zones) corrupts the account database | Broker validates against the settings schema; bounded lengths; host tests with malformed input |
| S3 | Fyxa, or text Fyxa reads, widens Fyxa's own permissions | Fyxa has no handle to the permission store; permission changes are not in the repair allowlist; loosening needs password on the trusted path |
| S4 | A later app imitates setup or the Fyxa permission screen to trick the owner | Setup runs before any app exists; later permission changes only on the trusted path |
| S5 | Data leaves the machine before the owner has chosen anything | No network interface is brought up, and no network-capable service starts, during setup unless the owner picks "Connect"; after setup only the features turned on may use the network. The network activity view (privacy.md) must show this |
| S6 | Password or recovery code leaks | Hashed with Argon2id at once, buffer zeroed, never logged or written to the setup-state record or crash records |
| S7 | Power loss leaves a half-made account or mixed settings | Single commit point (§5.3); `IN_PROGRESS` with no account restarts setup cleanly |
| S8 | Setup crashes and blocks boot of a new install | Health checkpoint at "setup screen drawn" (§2); a setup crash after that restarts setup, and repeated crashes offer Sentinel recovery like any failed boot |

**Recovery links:**

- Sentinel works on a machine where setup never finished. With no account, Protected repairs need only on-screen confirmation, exactly as SECURITY_DESIGN §6.2 says ("re-authentication if accounts exist").
- Once setup is complete, Protected repairs in Sentinel need the owner's password or, if created, the local recovery code (only for the password reset in §4.2).
- "Run setup again" or "reset to factory settings" is **not** a Sentinel operation. Reinstalling stays on the Never list.
- Setup never changes Secure Boot state, firmware variables, or keys. It only shows the status, using the same "UNVERIFIED" wording as the boot menu (SECURITY_DESIGN §4.5).

## 8. Memory and speed budget

Targets to measure once the code exists, not promises:

- Setup is a single user-space program drawing with the software renderer in the **Low power** tier from `desktop-glass.md` §3.4 (flat tint, no live blur) unless Desktop decides otherwise. Target: under **32 MiB** resident including fonts.
- No compositor effects, network stack, audio service, or Fyxa model are started during setup unless the owner's choices need them (network only after "Connect").
- Fyxa's model is never loaded during setup; only its size is read from the package manifest.
- Setup exits completely before the desktop session starts, so its memory is returned before login.
- Target: screen-to-screen response under 100 ms on the 4 GiB reference machine.

## 9. Accessibility and language

- Accessibility options must be reachable on screen 1 without reading the screen (documented key combination, and spoken once a screen reader exists).
- All setup text comes from translation files; no screen hard-codes English.
- Keyboard-only use must work for every screen; mouse is optional.

## 10. What setup needs from other areas

| Area | What |
|---|---|
| **Desktop** | The look of all eight screens (all visual details are open); keyboard focus order and accessibility; a text field with layout switching; the trusted path for later Fyxa and privacy changes; a Settings app with the pages named in §4; a way to start the setup session in place of the login screen |
| **Storage** | A protected system store with dual-slot records and a multi-record atomic commit (or ordered writes with flush and a single commit record); the account database location; the owner's home directory created at Finish; file formats for the stores in §5.2 |
| **Kernel core** | Process credentials so the `setup` identity and Fyxa's service identity are enforced by the kernel; the privileged broker and authenticated IPC; the health checkpoint call (SECURITY_DESIGN §7); a readable real-time clock for setting the time |
| **Drivers and networking** | Network interfaces stay down at boot until a policy says to bring them up; a way to list networks without connecting; optional MAC address randomization (later) |
| **Security and recovery (this area)** | Settings schema and defaults file, setup-state record and its parser, broker operations for setup, Fyxa grant model, Sentinel's password-reset operation for the recovery code |

## 11. Proposed PR sequence

Each step is small and host-tested. Steps 2 to 5 need nothing from other areas.

1. This document and the roadmap item.
2. Done: **Setup-state record** format and parser (pure, bounded, dual-slot selection) in Rust (`rust/kernel/src/setup_state.rs`), host tests with malformed records, following the pattern of `boot/state/boot_state.h`.
3. Done: **Settings schema and defaults file** as data (`etc/starstruckos/setup-defaults.conf`), plus a host check (`scripts/check-setup-defaults.py`, `make test-setup-defaults`) that every privacy, network, and Fyxa-acting default is off.
4. Done. **Fyxa grant model**: the permission levels as a typed structure, the "tighten without password, loosen with password" rule, and the check the executor runs against a plan step, all as pure logic with host tests.
5. Done. **Setup flow state machine**: screen order, Back/Next/Skip, which screens are required, what Back keeps or clears, and the commit step, as pure logic with host tests (no drawing).
6. Broker operations for setup and the commit transaction, once the broker and protected store exist.
7. Screens, with Desktop, once the desktop can run a separate user-space program.

## 12. Decisions taken

These were open questions in the first draft. They were settled for this design by picking the option that best fits the project's goals (easy for people coming from Windows and Linux, low memory, private, anonymous, secure). Each is reversible and can be changed in a later design PR.

- **D1. Update checks stay off, with a local reminder.** An update check tells a server that some StarstruckOS machine exists at an IP address, so it stays off by default to keep the "nothing leaves the machine unless you turn it on" promise. To avoid machines quietly missing security fixes, screen 7 explains the trade-off in one sentence, and while checks are off the system shows a local reminder every 30 days (no network involved) with "Check now", "Turn on automatic checks" and "Remind me later". Updates from local media always work.
- **D2. A password is required.** The first account is the administrator, and elevation through the broker needs the owner's password (privilege-management.md). A password-free administrator would make every elevation prompt meaningless. Automatic login, if ever added, is a later Settings choice that still keeps the password for administrator tasks.
- **D3. The local recovery code is offered but not pre-selected** (§4.2). Without it, an offline machine has no way back from a forgotten password except reinstalling, which is harsh for people new to StarstruckOS. It is hashed, authorizes only a password reset in Sentinel, and the owner can skip it.
- **D4. Help in recovery follows the Fyxa switch.** It only explains Sentinel's findings in plain words, which is reading, not acting ("Reading is free"). It never runs or approves repairs, recovery stays offline, and Sentinel works the same without it. The owner can still turn it off on its own.
