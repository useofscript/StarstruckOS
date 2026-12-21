# Signed key list (release keys and withdrawing them)

Status: format and checker done (Dec 21, 2026). Not wired in yet: the loader and the updater still take their trusted keys from a fixed table (`keys-c`). Code: `boot/state/key_list.{h,c}`, test writer `boot/tools/key_list_writer.{h,c}`, tests `boot/tests/key_list_test.c` (`make test-key-list`, part of `make test`). Design: [SECURITY_DESIGN.md §5.2](SECURITY_DESIGN.md#52-keys).

## The idea in one paragraph

StarstruckOS has one **root key** that never signs a release. It is kept offline, on a machine that never touches a network, and it signs only a short **key list**: the few **release keys** that may sign boot manifests, system updates or WRAITH definitions, each for a limited time. Machines pin only the root's public half. If a release key leaks, the root signs a new list with a higher **sequence number** that leaves the key out. Each machine stores the highest sequence it has accepted, so an older list that still names the leaked key is refused from then on, even though it is genuinely signed.

## Byte layout (version 1)

All numbers little-endian. Total size = 64 + 64 × key_count + 64.

Header, 64 bytes:

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 4 | magic | `"SSKL"` (0x4C4B5353) |
| 4 | 2 | version | 1 |
| 6 | 2 | header_size | 64 |
| 8 | 4 | total_size | must equal the file size |
| 12 | 2 | key_count | 1 to 16 |
| 14 | 2 | entry_size | 64 |
| 16 | 8 | sequence | 1 or more; only goes up |
| 24 | 8 | issued_at | seconds since 1970 (UTC) |
| 32 | 8 | expires_at | later than issued_at |
| 40 | 8 | root_key_id | first 8 bytes of SHA-512(root public key) |
| 48 | 16 | reserved | zeros |

Key entry, 64 bytes each:

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 32 | public_key | Ed25519 release key; not the root key; no key twice |
| 32 | 8 | not_before | seconds since 1970 |
| 40 | 8 | not_after | later than not_before |
| 48 | 4 | usage | 1 boot manifests, 2 system updates, 4 WRAITH definitions (any mix, not 0) |
| 52 | 12 | reserved | zeros |

Then a 64-byte Ed25519 signature by the root over everything before it. Key ids are not stored; they are worked out from each public key, so they can't disagree.

## Checks, in order

`starstruck_key_list_verify` returns the first failure and zeroes its output:

1. **Structure**: every rule above.
2. **Root**: `root_key_id` must match a pinned root (a pinned entry whose id doesn't belong to its key is ignored).
3. **Signature** by that root over the whole list. A release key can never sign a list, so it can't extend its own life.
4. **Sequence**: at least the stored highest sequence. The same list again is fine.
5. **Freshness**, only when `check_time` is set (the updater): unknown clock, expired, or issued more than a day in the future are refused.

Then `starstruck_key_list_keys_for(list, use, check_time, now, ...)` gives the keys that may sign one kind of file, in the same form the boot manifest and update manifest checkers already take as their trusted keys. With `check_time`, a key is given only inside its window (`not_before <= now < not_after`).

## How each part uses it (once wired in)

- **Updater** (`check_time` on): checks the key list shipped with the update or stored on the machine, then checks the bundle with `keys_for(UPDATE)` or `keys_for(DEFINITIONS)` for a definitions-only bundle. After a successful update it stores the list's sequence as the new minimum.
- **Loader** (`check_time` off): checks the stored list against the pinned root and the stored minimum sequence, then checks the boot manifest with `keys_for(BOOT)`. It ignores time on purpose: a PC with a dead clock battery must still boot. A leaked key is withdrawn through the sequence, which needs no clock.
- **Release tooling**: `starstruck-boot-sign key-list` and `verify-key-list` (below).

## Making a key list

The root key is made once, on an offline machine, with `keygen`. Neither it nor any release key ever goes in the repository.

```sh
# On the offline machine: list 1 allows key A for everything and key B for updates, for a year.
starstruck-boot-sign key-list root.key list-1.kl --sequence 1 \
    --key release-a.pub boot,update,definitions 365 \
    --key release-b.pub update 365 [--days 90]

# Key B leaked: list 2 leaves it out.
starstruck-boot-sign key-list root.key list-2.kl --sequence 2 \
    --key release-a.pub boot,update,definitions 365

# Check a list as the updater would (or as the loader would, with --no-time).
starstruck-boot-sign verify-key-list root.pub list-2.kl --minimum-sequence 1

# Check an update bundle through a list: PUBLIC is then the root key.
starstruck-boot-sign verify-update root.pub update-100 --installed 95 --key-list list-2.kl
```

`key-list` reads each release key's 32-byte public file, gives it a window from `--issued` (default now) for the given number of days, and signs the list with the root. It checks the result with the machine's own code before writing, and refuses to overwrite a file. `verify-update --key-list` picks the keys allowed for that kind of bundle (system update or WRAITH definitions).

`make test-update-pack` covers 25 key list cases with throwaway keys:
- good lists, and a newer list that withdraws a key;
- a missing sequence or key, bad uses, the root listed as a release key, the same key listed twice;
- an older list refused, with and without time checks;
- an expired list, an unknown root, an edited list;
- an update by a withdrawn key, and a definitions bundle by a key without that use;
- a key whose own window has ended.

## Replacing the root key

The root key can be replaced on purpose, for example when it gets old or a safer algorithm comes along. Code: `boot/state/root_rotation.{h,c}`, tests `boot/tests/root_rotation_test.c` (`make test-root-rotation`, part of `make test`). Done Dec 21, 2026.

A **rotation record** ("SSRR", 208 bytes, little-endian) says "root number N is replaced by this new key":

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 4 | magic | `"SSRR"` (0x52525353) |
| 4 | 2 | version | 1 |
| 6 | 2 | size | 208 |
| 8 | 8 | number | 1 or more; only goes up |
| 16 | 8 | issued_at | seconds since 1970; for people, never checked |
| 24 | 8 | old_root_key_id | the root being replaced |
| 32 | 32 | new_root_public_key | not the old root |
| 64 | 16 | reserved | zeros |
| 80 | 64 | old root's signature | over bytes 0 to 79 |
| 144 | 64 | new root's signature | over bytes 0 to 79 |

`starstruck_root_rotation_verify(record, current_root, stored_number)` accepts it only if it names the machine's current root, its number is above the stored one, and **both** signatures are right: the old root names its successor, and the new root shows it really holds its private half. The machine then pins the new root in place of the old one and stores the number, in one commit with the key list ([STORAGE_NEEDS.md](STORAGE_NEEDS.md)). Key lists signed by the old root are refused from then on. A machine that missed several rotations applies them in order, each naming the root before it. No time rule applies, so a wrong clock never blocks a rotation; the number stops replays.

With the signing tool, on the offline machine:

```sh
# Replace root 1 by root 2. Both secret keys are needed, so this is done offline.
starstruck-boot-sign rotate-root root.key root-2.key rotation-1.rr --number 1

# Check it as a machine on root 1 would, and save the new root's public key.
starstruck-boot-sign verify-root-rotation root.pub rotation-1.rr --write-new-public root-2.pub
```

`make test-update-pack` covers 13 rotation cases:
- making records, and refusing an existing file, a missing number or the same key;
- checking a record and saving the new key;
- refusing a replay, skipping ahead, going back, and an edited record;
- after rotating, accepting key lists signed by the new root and refusing the old root's.

What this does not do: it can't protect against a **stolen** root key, because whoever holds it could sign a rotation to a key of their own. That is why the root lives on a machine that is never online and is used only a few times a year. If it were ever stolen, the way back is a fresh install from trusted media.

## Choices made (and why)

- **Root signs keys, release keys sign releases.** A leaked release key can be withdrawn without touching any machine's pinned key. The root stays offline because it's used only a few times a year.
- **Withdraw by sequence, not by a separate revocation file.** A newer list that leaves a key out is the revocation. One file, one number to store, nothing to keep in sync, and it works offline from a USB stick like every other update.
- **Time windows for release keys**, so a forgotten key stops signing on its own. Applied by the updater only, never at boot.
- **Uses per key** (boot, update, definitions), so a key that only signs virus definitions can't sign a kernel.
- **At most 16 keys** keeps the list under 1.2 KiB, small enough for the loader and the protected state area.
- **Same family as the other manifests**: Monocypher Ed25519, byte-by-byte parsing, no allocation, no C library; the freestanding build is checked in `make test-key-list`.

## Still to do

- Wiring: loader and updater take their keys from the stored list; the protected state area stores the list and its highest sequence (needs Storage, [STORAGE_NEEDS.md](STORAGE_NEEDS.md)).
