# Boot manifest format (version 1)

**Status:** structure checker in `boot/state/boot_manifest.{h,c}` (`make test-boot-manifest`) and signature and hash checks in `boot/state/boot_verify.{h,c}` (`make test-boot-verify`), both with host tests. Cryptography: Monocypher, see [CRYPTO_DECISION.md](CRYPTO_DECISION.md). The UEFI loader checks the manifest before it starts the kernel (`boot/uefi/boot_signature.{h,c}`, `make test-boot-signature`, `make test-uefi-signed-boot`).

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

## What the loader does

`\EFI\STARSTRUCK\boot.manifest` is read into a fixed buffer, then `starstruck_boot_signature_check` (`boot/uefi/boot_signature.h`) runs after the kernel file is read and **before** any ELF parsing or staging:

1. `starstruck_boot_verify_manifest` with the keys built into the loader and the minimum SVN.
2. Find the entry whose path matches the kernel path from `starstruck.conf` (case-insensitive, as FAT is), then `starstruck_boot_verify_image` on the file in memory.

| Result | Enforcement on | Enforcement off |
|---|---|---|
| Verified | Boot. Log `boot signature verified; security version: N` | Same |
| Any failure (no manifest, no keys, damaged, unknown key, bad signature, too old, kernel not listed, kernel changed) | Refuse the kernel. Log `boot signature check failed: <reason>; kernel refused` | Boot after the console and log show `boot signature UNVERIFIED: <reason>; starting anyway because enforcement is off` |

Enforcement is on when firmware Secure Boot is on (`SecureBoot` variable is 1) or when the loader was built with `BOOT_REQUIRE_SIGNED=1`.

Not done yet, and left for later steps: falling back to a known-good slot or Sentinel recovery after a refusal (needs A/B slots, §5.3), and reading the minimum SVN from the protected boot-state area (today it is fixed at build time with `BOOT_MINIMUM_SVN`).

## Signing tool and keys

`make boot-sign-tool` builds `build/starstruck-boot-sign`, a host tool:

```sh
build/starstruck-boot-sign keygen release.key release.pub
build/starstruck-boot-sign sign release.key boot.manifest --svn 1 --release 42 \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' build/kernel.elf
build/starstruck-boot-sign verify release.pub boot.manifest
```

`keygen` writes the secret key with owner-only permissions and never overwrites a file. `sign` checks its own output before writing it. Private keys are never committed; keep them offline.

The loader's trusted keys come from `BOOT_PUBKEYS` at build time:

```sh
make uefi-app BOOT_PUBKEYS="release.pub" BOOT_REQUIRE_SIGNED=1 BOOT_MINIMUM_SVN=1
```

A plain `make uefi-app` has no keys and no enforcement, so development boots show the UNVERIFIED warning unless Secure Boot is on. `make test-uefi-signed-boot` makes throwaway keys on every run and boots a require-signed loader under OVMF with: a valid manifest, a newer one, a changed kernel byte, another key, an edited manifest, an older SVN, a kernel that is not listed, and no manifest.
