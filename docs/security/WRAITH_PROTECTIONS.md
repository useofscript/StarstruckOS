# Fyxa WRAITH protections: Windows Security style

**Status:** plan, Dec 21, 2026. Extends [WRAITH.md](WRAITH.md). Owner's ask: make WRAITH work like the antivirus in Windows, with PUP scanning, app and browser control, behavior monitoring, and protections that can be turned off only after an "Are you sure?" warning.

Everything here runs on the device. No cloud lookups, no reputation service, no telemetry: nothing about a file, a program or a detection leaves the PC.

## 1. The protections

Five protections, all **on** by default. Each is a separate setting.

| Setting | What it does | Windows equivalent |
|---|---|---|
| **Real-time protection** | Checks programs and files against the bad-file list and bad patterns when they start or open, and moves sure matches to quarantine. | Real-time protection |
| **Unwanted app blocking** | Also catches PUPs (potentially unwanted programs): adware, browser toolbars, hidden coin miners, bundled "offers". They are asked about, never removed without the owner. | Potentially unwanted app blocking |
| **Behavior monitoring** | Watches running programs for dangerous actions (encrypting or renaming lots of your files, changing system areas, hiding, sneaking into startup) and stops or blocks them. | Behavior monitoring, ransomware protection |
| **Check apps and files** | Before an app or file from outside (downloaded, from a USB drive, from another PC) runs for the first time, asks the owner. | App and browser control, "Check apps and files" |
| **Check downloads** | Scans each new file from outside as soon as it arrives, before anyone opens it. | SmartScreen for downloads |

How they fit together:

- Real-time protection decides **malware** at start and open. Unwanted app blocking decides **PUPs** with the same checks, but only ever asks.
- Check apps and files is a consent step, not a detection: it still asks when real-time protection is off.
- Check downloads uses the same scan as real-time protection, at a different time (arrival instead of first open). With it off, a downloaded file is still checked when it starts, if real-time protection is on.
- Behavior monitoring catches what no definition knows yet, so it matters most for new malware.

Scheduled scans, quick, full and folder scans stay as in WRAITH.md §3.3. On-demand scans follow the same settings: with unwanted app blocking off, scans do not report PUPs.

## 2. Turning protections off and on

Rules (Rust, `rust/wraith/src/settings.rs`, with tests):

1. **Turning on never asks.** One tap, no warning, no password. Safety should be easy to get back.
2. **Turning off always warns first.** The warning says, in plain words, what protection is lost. The safe button (*Keep it on*) is the default; the other is *Turn off*. Then the owner's password is asked, as in WRAITH.md §7.
3. Both steps are shown on the **trusted path** (SECURITY_DESIGN §2.6), so no app can fake, draw over or click them.
4. **Real-time protection** offers three ways off: *for 1 hour*, *until restart* (both come back by themselves, like Windows), or *until I turn it back on*. The other four turn off until turned back on.
5. A warning is tied to the exact state it was shown for. If settings changed in between (for example another window turned the protection on again), confirming does nothing and the screen asks again.
6. Only the owner can turn a protection off. **No app API** changes these settings. **Fyxa cannot turn any protection off**, and never suggests it (WRAITH.md §7.1).
7. While any protection is off, the status card says *Needs attention* and names it, with a *Turn on* button. This never goes away by itself, so a protection is not silently left off.

Settings are stored in WRAITH's protected state area (WRAITH.md §10), as a small record with a checksum. A damaged or missing record means **all protections on**, never off.

## 3. Unwanted apps (PUPs)

**Category from the name.** A definition whose detection name starts with `PUP.` is an unwanted app, for example `PUP.Adware.SearchBar`, `PUP.Miner.HiddenCoin`, `PUP.Bundler.OfferPack`. Every other name is malware. This needs **no change to the definitions format** (WRAITH.md §4): names are already in it, and names are plain ASCII shown as they are.

Rules:

- A PUP match never moves a file to quarantine by itself, even if its definition is marked high confidence. The owner is asked: *Remove* (quarantine, default) / *Allow this app* (password, adds it to the allow-list despite that detection) / for a start, *Don't run*.
- With unwanted app blocking **off**, PUP matches are ignored (at start, in download checks and in scans). Malware matches are not affected.
- If a file matches both a malware entry and a PUP entry, the malware result wins.

**For the update thread (definitions authoring, not the format):** keep `PUP.` names on PUP entries, and do not mark PUP entries high confidence (WRAITH ignores that flag for PUPs anyway). An explicit category field is **not needed now**; if one is wanted later, it would be one byte in the hash and pattern records, and the name rule above would remain as the fallback.

## 4. App and browser control

**Check apps and files** is the first-run question from WRAITH.md §3.2, now a setting:

- On (default): a program **from outside** that is not on the allow-list is not started until the owner answers *Don't run* (default) / *Run once* / *Always allow this file* (password).
- Off: programs from outside start without that question. Malware and PUP checks still apply if those protections are on.
- "Unknown or unsigned" in StarstruckOS terms means **from outside**: not part of the base system and not a signed package. The owner's own builds are not asked about (developers would drown in questions), but they still get the malware and PUP checks.

**Check downloads** (needs Storage's "new file from outside" notification, WRAITH.md §10):

- When a file arrives from outside (browser download, copy from a USB drive or network share), WRAITH scans it once at low priority, before it is opened.
- Malware with a sure match: moved to quarantine, one notification. Other malware matches and PUPs: the file is marked blocked and the owner is asked the next time it is opened, or from the notification.
- Clean: nothing happens; the first-run question still comes when it is started, if Check apps and files is on.
- Off: nothing is scanned on arrival.

There is no website reputation check: that would mean telling a server which sites the owner visits.

## 5. Behavior monitoring

A small rules engine (`rust/wraith/src/behavior.rs`) gets events about running programs and returns a verdict. It does not look at file contents beyond what an event carries.

| Behavior | Rule (first version) | Action |
|---|---|---|
| **Ransomware-like file changes** | One program, in 10 seconds: 20 or more of the owner's files overwritten with scrambled-looking content, renamed to a new extension, or deleted after being copied | **Stop** the program (suspend it) and ask the owner: *End it* (default) / *Let it continue* |
| **Deleting recovery points or backups** | Any program other than the system's own recovery tools | **Stop** and ask |
| **Writing to protected system areas** | Any change to the system slot, boot files, WRAITH's files or other programs' install folders by a program that is not the system updater or package manager | **Block that action**, notify |
| **Sneaking into startup** | Adding itself to startup, scheduled tasks or login items, when it is not a package being installed by `spm` | **Hold** the change and ask: *Don't allow* (default) / *Allow* |
| **Hiding itself** | Deleting its own program file while running, taking the name of a system program, or hiding from the process list | **Flag**: notify, keep it running |
| **Reaching into other programs** | Reading or writing another program's memory, or attaching as a debugger, without the owner starting a debugger | **Stop** and ask |

Details:

- **Owner's choice wins.** *Let it continue* or *Allow* adds the program to a behavior allow-list for that behavior only (backup tools, archivers and disk encryptors legitimately rewrite many files).
- **Light:** state for at most 64 recently active programs, a few counters each, kept in a fixed table (about 4 KiB). No allocation, no timers: counts are kept in one-second slots and old slots are dropped when the next event comes.
- **Time:** events carry a monotonic time in milliseconds from the kernel. The engine never reads a clock.
- Thresholds are constants in one place so they can be tuned once real programs run on the system.

### 5.1 Hooks needed from Kernel core (not built here)

WRAITH defines these as Rust interfaces with tests; Kernel core decides how to deliver them. Nothing in Kernel core's code is changed by this work.

| Hook | Kind | Carries |
|---|---|---|
| **Process start** | Synchronous, 2 s limit (already in WRAITH.md §10) | file handle, origin, process id |
| **File change events** | Asynchronous, may be dropped under load | process id, kind (overwrite, rename, delete, create), whether the file is one of the owner's (Home folders, user data), whether the extension changed, a content hint (scrambled-looking yes/no, from a sample of the first written block) |
| **Guarded actions** | Synchronous, 2 s limit; the kernel waits for allow or block | process id, kind (protected area write, startup entry, recovery point delete, memory access to another process, debugger attach), target class |
| **Process control** | Command from WRAITH | suspend, resume, end a process; only WRAITH's system identity may send it |
| **Process facts** | Lookup | origin of the program file, whether it is the system updater, `spm`, or a recovery tool, whether the owner started it from a trusted launcher |

If the hooks are missing or the service does not answer in time, guarded actions are **allowed** and file events are ignored: behavior monitoring must never stop the system from working. Real-time protection keeps its own fail-closed rule (WRAITH.md §3.2).

## 6. What Desktop needs

Desktop builds these in its glass style on the Protection screen (WRAITH.md §9), under a heading **Protection settings**. Text is final unless Desktop finds it too long for the layout.

### 6.1 Toggles

| Setting (id) | Name shown | Description shown under the name |
|---|---|---|
| `RealTime` | Real-time protection | Checks apps and files when they start or open, and blocks known threats. |
| `UnwantedApps` | Unwanted app blocking | Catches adware, toolbars, hidden coin miners and other apps you probably didn't mean to install. Asks before removing anything. |
| `Behavior` | Behavior monitoring | Stops apps that act like ransomware, change system files, hide themselves or add themselves to startup. |
| `CheckApps` | Check apps and files | Asks you before an app from the internet, a USB drive or another computer runs for the first time. |
| `CheckDownloads` | Check downloads | Scans new downloads and copied files as soon as they arrive, before you open them. |

### 6.2 "Are you sure?" warnings (turning off)

Title for all: **Turn off *name*?** Buttons: **Keep it on** (default, highlighted) and **Turn off**. After *Turn off*, the password prompt.

| Setting | Warning text |
|---|---|
| `RealTime` | Your PC won't check apps and files for known threats when they start or open. Malware could run without being stopped. Choose how long: *For 1 hour* / *Until restart* / *Until I turn it back on*. |
| `UnwantedApps` | Adware, toolbars, hidden coin miners and bundled offers won't be caught. They can slow your PC, show ads or change your browser. |
| `Behavior` | Your PC won't stop apps that start encrypting your files, change system files, hide themselves or add themselves to startup. New threats that aren't on the list yet could do damage. |
| `CheckApps` | Apps from the internet, USB drives and other computers will run without asking you first. |
| `CheckDownloads` | New downloads and copied files won't be checked until you open them. |

After turning off, the status card shows *Needs attention: name is off* with a **Turn on** button.

### 6.3 Interface

`rust/wraith/src/settings.rs` (pure logic; the WRAITH service holds the state and calls it):

| Function | Use |
|---|---|
| `ProtectionSettings::default()` | all on |
| `settings.is_on(protection, now)` | for drawing each toggle |
| `request_turn_off(&settings, protection, how)` → `TurnOffWarning` | title, warning text, choices of how long (real-time only) and a token tying it to the shown state |
| `confirm_turn_off(&mut settings, &warning, password_ok, now)` | applies it; refuses a stale warning or a missing password |
| `turn_on(&mut settings, protection)` | no warning, no password |
| `settings.tick(now)` / `settings.restarted()` | brings back a timed or until-restart pause |
| `settings.status(now)` | *Protected* or *Needs attention* with the list of what is off |
| `name(protection)`, `description(protection)` | the texts in §6.1, so they live in one place |
| `encode()` / `decode()` | the stored record; damage means all on |

Over IPC these become `set_option` / `pause` / `resume` from WRAITH.md §9, each turn-off carrying the trusted-path confirmation and password tokens.

## 7. Build order

1. This plan.
2. `settings.rs`: the five settings, warnings, turn off and on, timed pauses, status, stored record.
3. PUP category and the launch decision taking the settings (`launch.rs`), plus the download check decision.
4. `behavior.rs`: events, per-program counters, rules and verdicts, the behavior allow-list.
5. Later, once Kernel core and Storage provide the hooks: the WRAITH service wires these together.

## 8. What runs today (Dec 23, 2026)

Storage's WRAITH pieces (`docs/architecture/storage.md`) are in, so the first parts of the service run inside the kernel's desktop task until WRAITH gets its own process (`kernel/x86_64/kernel.c`, `wraith_service_start` / `wraith_service_poll`; rules in `rust/kernel/src/wraith_service.rs`):

- **Check downloads:** every Downloads notice is read and checked. A sure malware match is moved into Storage's quarantine with WRAITH's record (`quarantine.rs`). Possible malware and unwanted apps are left in place and reported; the Protection screen will ask the owner once it shows findings. If notices were lost, the whole Downloads folder is checked.
- **Settings kept:** the Settings > Protection choices are saved in WRAITH's store (list `STARSTRUCK_WRAITH_LIST_SETTINGS`) when they change and loaded at start. Missing or damaged means every protection on.
- **Live mode writes nothing:** no settings save and nothing moved; a sure match is reported and left in place.
- **Definitions:** until Storage keeps a saved copy of a real `wraith.defs`, WRAITH uses its built-in test definitions (`rust/wraith/src/builtin.rs`): the standard EICAR antivirus test file (an exact copy is quarantined) and a test line for an unwanted app. Any real definitions file is newer and replaces them.

Not yet: the allow-list (needs the owner's Restore and Allow buttons on screen), the start-of-program check (needs the kernel's launch hook to reach this service), behavior monitoring (needs file change events), and the state list with the highest definitions version (waits for the saved definitions copy).
