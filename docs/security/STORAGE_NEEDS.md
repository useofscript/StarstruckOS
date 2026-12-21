# What security and recovery need from Storage

One list of everything the security and recovery area waits on from the Storage area, so it can be passed on in one go. Storage owns the disk layout and decides how each item is stored. This page only says what must be true. Each row links to the document with the full rules.

Written Dec 21, 2026 against `main`. Nothing here asks Storage to change course; the security code for each item already exists as tested logic and waits only on a place to keep its data.

## 1. Two release slots (A and B)

| Need | Detail |
|---|---|
| What | Two slots, each holding one whole release: boot manifest, kernel, later initrd and the rest of the base system, plus `wraith.defs` when the release carries one. |
| Read by | UEFI loader (files from each slot, through the EFI file or Block I/O protocols); the running system. |
| Written by | The updater only, and only the slot that is **not** the default. |
| One simple layout | `\EFI\STARSTRUCK\A\` and `\EFI\STARSTRUCK\B\` on the EFI System Partition; larger parts in matching A/B partitions later. |
| Rules | [UPDATE_SLOTS.md](UPDATE_SLOTS.md#what-this-needs-from-storage) |

## 2. A small protected state area

Small records that must survive power cuts. Every record below uses the same pattern: **two copies, each in its own sector or block**; a write goes to the older copy, then a flush, and only then is it reported as done. A torn write may damage the copy being written, never the other one. Ordinary programs can't read or write the area; only the boot path, the updater and the privileged broker can.

| Record | Size | Read by | Written by | Defined in |
|---|---|---|---|---|
| Boot state | 2 × 48 bytes | loader, kernel | loader, kernel after the health checkpoint | `boot/state/boot_state.h` |
| A/B slot record ("SSUS") | 2 × 64 bytes | loader, updater | loader (counts trial boots), running system (marks healthy), updater, Roll back | [UPDATE_SLOTS.md](UPDATE_SLOTS.md) |
| Setup-finished record | 2 × 32 bytes | kernel at start | first-boot setup | `rust/kernel/src/setup_state.rs`, [FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md) |
| Key list copy ("SSKL") | up to 1,152 bytes | loader, updater | updater | [KEY_LIST.md](KEY_LIST.md) |
| Highest key list sequence | 8 bytes | loader, updater | updater | [KEY_LIST.md](KEY_LIST.md) |
| Pinned root key(s) and rotation number | 32 bytes per root (1 to 2) + 8 bytes | loader, updater | installer; updater on a root rotation | [KEY_LIST.md](KEY_LIST.md) |
| Recovery loop guard ("SSRG") | 2 × 32 bytes | loader, kernel, Sentinel | loader (before starting recovery, and the boot menu's "Try recovery again"), Sentinel when recovery is up, kernel after the health checkpoint | [RECOVERY_GUARD.md](RECOVERY_GUARD.md) |
| WRAITH highest definitions version | 8 bytes | WRAITH service | WRAITH service | [WRAITH.md §5.3](WRAITH.md#53-no-going-back) |

The key list copy, the highest sequence and the pinned root(s) must be **written together** (one commit), so a power cut never leaves a new sequence next to an old list.

## 3. Larger protected stores

Not read by the loader; written only through the privileged broker.

| Store | Size | Rules | Defined in |
|---|---|---|---|
| WRAITH definitions copy | up to 16 MiB | replaced as a whole, only after the new file passed its checks; the old copy stays until the new one is flushed | [WRAITH.md §5.3](WRAITH.md#53-no-going-back), `rust/wraith/src/loading.rs` |
| WRAITH allow-list | small (SHA-256 per entry) | owner changes only, with the password | [WRAITH.md §6](WRAITH.md) |
| WRAITH quarantine area | grows with use | not executable, not readable by apps, never emptied by age | [WRAITH.md §6](WRAITH.md) |
| Protected system store (accounts, policy, privacy settings) | small | dual-slot records and a multi-record atomic commit, or ordered writes with flush and one commit record | [FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md) |
| Update settings, state and history | under 2 KiB | settings and state saved when `apply` says so; history is 32 entries | [UPDATE_SETTINGS.md](UPDATE_SETTINGS.md) |
| Repair journal ("SSRJ") | 64 bytes per entry; 64 KiB (1,024 entries) is plenty | append only, in order, flushed after every entry before the next step goes on; unused space reads as zero; old finished plans may be trimmed from the start; readable and writable by Sentinel recovery only | [REPAIR_JOURNAL.md](REPAIR_JOURNAL.md) |

## 4. File facts for WRAITH

| Need | Why |
|---|---|
| A per-file **"from outside" mark** (downloaded or copied from removable media or another machine) that survives copies on this machine and that apps can't remove | the launch check asks before the first run of such a file |
| A per-file **change counter** | verdicts are cached and a file is hashed once, not at every start |
| The **recorded SHA-256** of system-slot and package files | the launch check doesn't re-hash trusted programs |
| Later: change notifications for Downloads and removable-media mount events | scanning new downloads and plugged-in drives |

## 5. Other access

- **Read-only mounting** of the owner's disks for recovery diagnosis ([SECURITY_DESIGN.md §6](SECURITY_DESIGN.md)).
- **Access from UEFI** to the slots and the state area of section 2 (Block I/O), and from the running system through the kernel's block layer.

## Also needed from other areas

Listed for completeness; not Storage's:

- **Kernel core:** a health checkpoint call that user space triggers once the system is really up; then the loader's trial boots can be confirmed ([UPDATE_SLOTS.md](UPDATE_SLOTS.md)).
- **Desktop:** the Updates page, the Protection page and a trusted path for password prompts ([UPDATE_SETTINGS.md](UPDATE_SETTINGS.md), [WRAITH.md §9](WRAITH.md)).
