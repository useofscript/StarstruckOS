# Update manifest

Status: format and checker done (Dec 14, 2026). Nothing installs updates yet.
Code: `boot/state/update_manifest.{h,c}`, test writer `boot/tools/update_manifest_writer.{h,c}`,
tests `boot/tests/update_manifest_test.c` (`make test-update-manifest`, part of `make test`).

## What it is for

A base-system update is a **bundle**: one signed `update.manifest` plus the files it lists.
The updater checks the manifest completely, then checks every file against it, **before it
writes anything** to the spare slot ([UPDATE_SLOTS.md](UPDATE_SLOTS.md)). A bundle that fails
any check leaves the disk untouched.

Trust comes only from the Ed25519 signature. Where the bundle came from (USB stick, a file,
later a download) does not matter, so offline updates are as safe as online ones.
Nothing here sends anything anywhere: no device ID, account or usage data.

## Byte layout (version 1)

All numbers are little-endian. Total size = 80 + 160 × entry_count + 64.

Header, 80 bytes:

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 4 | magic | `"SSUM"` (0x4D555353) |
| 4 | 2 | version | 1 |
| 6 | 2 | header_size | 80 |
| 8 | 4 | total_size | must equal the file size |
| 12 | 2 | entry_count | 2 to 8 |
| 14 | 2 | entry_size | 160 |
| 16 | 4 | flags | 0 |
| 20 | 4 | security_version | anti-rollback number (SVN) |
| 24 | 8 | key_id | first 8 bytes of SHA-512(public key) |
| 32 | 8 | release_id | increases with every release |
| 40 | 8 | minimum_from_release | oldest installed release this update can upgrade from |
| 48 | 8 | issued_at | seconds since 1970 (UTC) |
| 56 | 8 | expires_at | must be later than issued_at |
| 64 | 2 | slot_layout_version | newest slot layout the update needs |
| 66 | 14 | reserved | zeros |

Entry, 160 bytes each:

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 4 | role | 1 boot manifest, 2 kernel, 3 initrd, 4 system file |
| 4 | 4 | flags | 0 |
| 8 | 8 | size | 1 byte to 1 GiB (a boot manifest: at most its own maximum size) |
| 16 | 64 | sha512 | SHA-512 of the file |
| 80 | 80 | name | see below, NUL-terminated, rest zero |

Then a 64-byte Ed25519 signature over everything before it.

Rules for the list:

- Exactly one boot manifest and one kernel; at most one initrd; system files are optional.
- Names use only `a-z 0-9 . _ -`, are 1 to 79 characters, do not start with `.` and are
  unique. There is no `/` or `\`, so a name can never point outside the slot.

## Checks, in order

`starstruck_update_manifest_verify` does all of these; the first failure is returned and the
output is zeroed:

1. **Structure**: every rule above.
2. **Key**: `key_id` must match a trusted key (a key table entry whose id does not belong to
   its key is ignored).
3. **Signature** over the whole manifest.
4. **Freshness**, so a mirror cannot quietly keep a machine on an old release:
   unknown clock → refused, `now >= expires_at` → expired, `issued_at` more than one day
   in the future → not yet valid. The caller can set `allow_stale` for an install the user
   started from local media on a machine with no trusted clock; this skips only the time
   rules.
5. **Rollback**: `security_version` must be at least the stored minimum (from the slot record).
6. **Newer**: `release_id` must be greater than the installed release.
7. **Upgrade path**: the installed release must be at least `minimum_from_release`.
8. **Slot layout**: the update must not need a newer slot layout than this system can write.

Then, for each file as it is read: `starstruck_update_manifest_check_file` (size and hash
computed while streaming) or `..._check_file_data` (whole file in memory). The hash comparison
takes the same time whether it matches or not.

Finally `starstruck_update_manifest_check_boot_manifest` checks the bundled boot manifest: its
hash must match the listing, it must pass the loader's own check with the same trusted keys and
minimum SVN, and its SVN and release must equal the update's. So the new slot can never hold a
boot manifest the loader would refuse.

## Choices made

- **Same family as the boot manifest** (same crypto, same parsing style, no allocation, no C
  library), so the loader, kernel and a recovery image can all link it. Freestanding build is
  checked in `make test-update-manifest`.
- **Expiry time inside the signed data** instead of a separate timestamp file: one file to
  check, nothing extra to keep in sync. Release tooling sets a short expiry (planned: 30 days)
  and re-signs when needed.
- **Plain names instead of paths**: the updater decides where files go in the slot; the bundle
  cannot.
- **One-day clock allowance** for `issued_at`, because PC clocks drift.

## Making a bundle

The signing tool (`make boot-sign-tool`, then `build/starstruck-boot-sign`) builds and checks
bundles. Keys are made with `keygen` and never go in the repository.

```sh
# 1. Sign the new release's boot manifest (same key, SVN and release as the update).
starstruck-boot-sign sign release.key boot.manifest --svn 5 --release 100 \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' kernel.elf

# 2. Pack the update. OUT_DIR must not exist yet.
starstruck-boot-sign pack-update release.key update-100 --svn 5 --release 100 --from 90 \
    --boot-manifest boot.manifest --kernel kernel.elf \
    [--initrd initrd.img] [--system apps.img apps.img ...] [--days 30]

# 3. Check it the way a machine on release 95 would.
starstruck-boot-sign verify-update release.pub update-100 --installed 95 --minimum-svn 4
```

`pack-update` copies each file into the folder under its bundle name (`boot.manifest`,
`kernel.elf`, `initrd.img`, or the name given with `--system`), hashing exactly the bytes it
writes, then writes `update.manifest`. Before it writes the signed manifest it runs the
updater's own checks over the whole folder; if anything fails, no signed manifest is left behind.
Expiry defaults to 30 days after `--issued` (default: now).

`verify-update` uses the real clock unless given `--now`; `--allow-stale` is for checking an
old bundle offline. `make test-update-pack` (part of `make test`) builds bundles with throwaway
keys and checks 24 good and bad cases: wrong key, expired, no clock, same release, too old to
upgrade, rollback, a changed or missing file, an edited manifest, a swapped boot manifest,
unsafe names and more.

## Still to do

- Root and online keys with expiry and revocation (SECURITY_DESIGN.md §5.2).
- The updater itself: read a bundle, check it, write the spare slot, then stage a trial boot.
  Waits on Storage providing the slots ([UPDATE_SLOTS.md](UPDATE_SLOTS.md#what-this-needs-from-storage)).
