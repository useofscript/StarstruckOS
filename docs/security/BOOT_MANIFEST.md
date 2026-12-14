# Boot manifest format (version 1)

**Status:** structure checker in `boot/state/boot_manifest.{h,c}` (`make test-boot-manifest`) and signature and hash checks in `boot/state/boot_verify.{h,c}` (`make test-boot-verify`), both with host tests. Cryptography: Monocypher, see [CRYPTO_DECISION.md](CRYPTO_DECISION.md). The UEFI loader does not read a manifest yet.

No manifest has been produced yet, so the format is still version 1. On Dec 14, 2026 the image hash changed from SHA-256 to SHA-512 (entries grew from 128 to 160 bytes) to match the chosen library.

The boot manifest is a small file on the EFI System Partition. It lists the files the loader may start, with the exact size and SHA-512 hash of each, and a security version number for anti-rollback. One Ed25519 signature covers the whole list, so the loader checks one signature and then cheap hashes ([SECURITY_DESIGN.md §4.2](SECURITY_DESIGN.md)).

## Layout

All integers are little-endian. The file is exactly `64 + 160 × entry_count + 64` bytes (at most 768), with no trailing data.

### Header (64 bytes)

| Offset | Type | Field | Rule |
|---:|---|---|---|
| 0 | u32 | magic | `0x4D425353` ("SSBM") |
| 4 | u16 | version | 1 |
| 6 | u16 | header_size | 64 |
| 8 | u32 | total_size | must equal the file size |
| 12 | u16 | entry_count | 1 to 4 |
| 14 | u16 | entry_size | 160 |
| 16 | u32 | flags | 0 |
| 20 | u32 | reserved | 0 |
| 24 | u8[8] | key_id | which pinned key signed this: first 8 bytes of SHA-512 of its public key |
| 32 | u32 | security_version | anti-rollback number (SVN) |
| 36 | u32 | reserved | 0 |
| 40 | u64 | release_id | shown in the boot menu and logs |
| 48 | u8[16] | build_id | shown in the boot menu and logs |

### Entry (160 bytes each)

| Offset | Type | Field | Rule |
|---:|---|---|---|
| 0 | u32 | role | 1 kernel, 2 initrd, 3 recovery |
| 4 | u32 | flags | 0 |
| 8 | u64 | image_size | 1 byte to 512 MiB |
| 16 | u8[64] | sha512 | SHA-512 of the whole file |
| 80 | char[80] | path | see below |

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

## Signature and hash checks

`boot_verify.h` puts the steps together so the loader cannot do them in the wrong order:

- `starstruck_boot_verify_manifest` parses the file, finds the trusted key named by `key_id`, checks the Ed25519 signature over the first `signed_size` bytes, then checks the SVN. It returns `OK`, `ERR_FORMAT` (with the structure check's reason), `ERR_UNKNOWN_KEY`, `ERR_SIGNATURE` or `ERR_ROLLBACK`, and clears its output on any failure. **Until it returns OK, nothing in the manifest is trusted.**
- A trusted key whose `key_id` does not match its public key is ignored, so a mistake in the key table cannot make the loader trust the wrong key.
- `starstruck_boot_verify_image` hashes an image in memory with SHA-512 and compares size and hash with its entry.
- Host tests cover RFC 8032 and FIPS 180 known answers, a changed byte at every position of a signed manifest, a signature by another key, unknown and mislabelled keys, rollback, and changed or wrong-sized images.

## Order the loader must follow (next step)

1. Read the manifest into a fixed buffer of at most `STARSTRUCK_BOOT_MANIFEST_MAX_SIZE` bytes.
2. `starstruck_boot_verify_manifest` with the built-in keys and the minimum SVN from the protected boot-state area. Stop on any error.
3. For each image: read it, `starstruck_boot_verify_image`, and only then stage it.

Failures follow the table in [SECURITY_DESIGN.md §4.5](SECURITY_DESIGN.md): with Secure Boot on, do not boot that entry and offer known-good or recovery; with it off, warn "UNVERIFIED".
