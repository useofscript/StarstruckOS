# Boot manifest format (version 1)

**Status:** format and structure checker implemented in `boot/state/boot_manifest.{h,c}` with host tests (`make test-boot-manifest`). Signature verification and hashing are **not** implemented yet; they wait for the cryptography decision in [SECURITY_DESIGN.md §4.6](SECURITY_DESIGN.md). The UEFI loader does not read a manifest yet.

The boot manifest is a small file on the EFI System Partition. It lists the files the loader may start, with the exact size and SHA-256 hash of each, and a security version number for anti-rollback. One Ed25519 signature covers the whole list, so the loader checks one signature and then cheap hashes ([SECURITY_DESIGN.md §4.2](SECURITY_DESIGN.md)).

## Layout

All integers are little-endian. The file is exactly `64 + 128 × entry_count + 64` bytes, with no trailing data.

### Header (64 bytes)

| Offset | Type | Field | Rule |
|---:|---|---|---|
| 0 | u32 | magic | `0x4D425353` ("SSBM") |
| 4 | u16 | version | 1 |
| 6 | u16 | header_size | 64 |
| 8 | u32 | total_size | must equal the file size |
| 12 | u16 | entry_count | 1 to 4 |
| 14 | u16 | entry_size | 128 |
| 16 | u32 | flags | 0 |
| 20 | u32 | reserved | 0 |
| 24 | u8[8] | key_id | which pinned key signed this |
| 32 | u32 | security_version | anti-rollback number (SVN) |
| 36 | u32 | reserved | 0 |
| 40 | u64 | release_id | shown in the boot menu and logs |
| 48 | u8[16] | build_id | shown in the boot menu and logs |

### Entry (128 bytes each)

| Offset | Type | Field | Rule |
|---:|---|---|---|
| 0 | u32 | role | 1 kernel, 2 initrd, 3 recovery |
| 4 | u32 | flags | 0 |
| 8 | u64 | image_size | 1 byte to 512 MiB |
| 16 | u8[32] | sha256 | hash of the whole file |
| 48 | char[80] | path | see below |

### Signature (64 bytes)

Ed25519 signature over every byte before it (`signed_size = total_size − 64`).

## Rules the checker enforces

- Every size, count, and offset must match exactly; reserved fields and flags must be zero, so future versions can use them safely.
- Exactly one kernel entry; at most one entry per role; unknown roles are rejected.
- Paths are absolute ESP paths: start with `\`, components of `A–Z a–z 0–9 . _ -` only, separated by single backslashes, no empty, `.` or `..` component, no trailing backslash. The field must contain a NUL, and every byte after it must be NUL.
- No two entries may name the same file. Comparison ignores letter case, because the ESP is FAT.
- On any failure the output is cleared, so a caller cannot use half-parsed data.
- The parser reads bytes one at a time (no structure casts, so alignment does not matter), allocates nothing, and uses no C library, so the UEFI loader can link it. The build checks this.

Helpers:

- `starstruck_boot_manifest_check_svn` rejects a manifest older than the stored minimum SVN.
- `starstruck_boot_manifest_find` returns the entry for a role.
- `starstruck_boot_manifest_check_image` compares a loaded file's size and hash (computed by the caller) with its entry, taking the same time whether the hashes match or not.

## Order the loader must follow (future integration)

1. Read the manifest into a fixed buffer of at most `STARSTRUCK_BOOT_MANIFEST_MAX_SIZE` bytes.
2. `starstruck_boot_manifest_parse`. Stop on any error.
3. Verify the Ed25519 signature over the first `signed_size` bytes with the pinned key named by `key_id`. **Until this step passes, nothing in the manifest is trusted.**
4. `starstruck_boot_manifest_check_svn` against the minimum SVN from the protected boot-state area.
5. For each image: read it, hash it, `starstruck_boot_manifest_check_image`, and only then stage it.

Failures follow the table in [SECURITY_DESIGN.md §4.5](SECURITY_DESIGN.md): with Secure Boot on, do not boot that entry and offer known-good or recovery; with it off, warn "UNVERIFIED".
