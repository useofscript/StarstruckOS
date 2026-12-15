# Decision: cryptography for boot signature checks

**Status:** accepted, Dec 14, 2026. Implements [SECURITY_DESIGN.md §4.6](SECURITY_DESIGN.md).

## What is needed

The UEFI loader has to check one Ed25519 signature over the [boot manifest](BOOT_MANIFEST.md) and hash every image the manifest lists. The code runs before any OS exists: no allocator, no C library, no network. Later the updater and the recovery tools (Rust user space) need the same two operations to check downloads offline.

## Choice

**[Monocypher](https://monocypher.org) 4.0.3**, vendored in `third_party/monocypher/`, used for:

- **Ed25519** signature checks (`crypto_ed25519_check`, from Monocypher's optional `monocypher-ed25519.c`), and
- **SHA-512** image hashes (`crypto_sha512`, the same file).

Because Ed25519 already needs SHA-512 internally, using SHA-512 for the image hashes too means the loader carries one hash function, not two. The manifest format changed from SHA-256 to SHA-512 to match; no manifest had been produced yet, so nothing is lost (see [BOOT_MANIFEST.md](BOOT_MANIFEST.md)).

## Why this one

Measured against the project's goals (easy for Windows and Linux users, small memory use, fast, private, anonymous, secure):

| Goal | How Monocypher meets it |
| --- | --- |
| Secure | Audited by Cure53 in 2020; the minor findings were addressed in release 3.1.2. Upstream tests it with known-answer vectors and checks it with formal-analysis tools (Frama-C, TIS). Rejects non-canonical signatures (`S ≥ L`). We use the newest release, 4.0.3 (June 2026), which fixes a timing leak when *signing*; the loader only *checks* signatures, which handles public data only. |
| No home-made crypto | We write no primitives. Our code only calls the library and compares results. |
| Small | About 50 KB of loader code for everything, measured with the loader's own compiler flags. Uses a few KB of stack and no heap. |
| Fast | SHA-512 is faster than SHA-256 in plain software on 64-bit CPUs, which is what a loader without special instructions runs. One signature check per boot. |
| Private and anonymous | Pure computation. No network, no telemetry, no files, no clock. |
| Fits the loader today | Plain C99 with only `stdint.h`/`stddef.h`. Compiles cleanly under the loader's `-Wall -Wextra -Werror -ffreestanding` flags and needs no outside symbols (checked by `make test-boot-verify`). |
| Easy for users and builders | SHA-512 is built into Windows (`certutil -hashfile FILE SHA512`, PowerShell `Get-FileHash -Algorithm SHA512`) and Linux (`sha512sum`), so anyone can check an image by hand. |
| Licence | BSD-2-Clause or CC0, at our choice. No obligations beyond keeping the notice. |

## Options not chosen

- **Rust `no_std` crates (`ed25519-dalek` with `curve25519-dalek` and RustCrypto `sha2`).** Good, audited code, and the long-term direction for Rust user space. Not chosen for the loader now because: the loader is C built with gnu-efi, and linking a Rust static library into its position-independent image is untested here; the crates bring about a dozen dependencies where the Rust workspace then had none (it now has `sha2` for WRAITH, see below); and builds would need crates.io access or a large vendored tree. **Revisit** when the loader moves to Rust, or when the Rust updater needs signature checks. If Rust code needs this before then, it can call the same vendored C through a small FFI wrapper so that both sides share one implementation.
- **Writing our own SHA-256 next to Monocypher.** Rejected: it adds code we would have to maintain and goes against "no home-made primitives".
- **BLAKE2b (also in Monocypher).** Fast and well regarded, but Windows has no built-in tool for it, which makes manual checks harder for users.
- **Larger libraries (OpenSSL, mbedTLS, libsodium).** Far bigger than needed, harder to build freestanding.

## How it is pinned and updated

- Upstream: `https://github.com/LoupVaillant/Monocypher`, tag `4.0.3`, commit `ab2b16dd619ad5f6979a4fbe69cfa324a6fcc35f`.
- Only four files are copied, unchanged: `src/monocypher.{c,h}` and `src/optional/monocypher-ed25519.{c,h}`, plus the licence. Their SHA-256 sums are listed in `third_party/monocypher/README.md`, so a reviewer can confirm they match upstream.
- `make test-boot-verify` checks the copy against RFC 8032 Ed25519 test vectors and FIPS 180 SHA-512 examples on every CI run, so a broken or altered copy fails the build.
- To update: copy the same four files from a new upstream tag, update the README (tag, commit, sums), run `make test-boot-verify`, and note the upstream changelog in the PR. No other changes in the same PR.

## Keys

- Signing keys are **never** stored in the repository.
- A key's 8-byte `key_id` is the first 8 bytes of SHA-512 of its public key, so ids cannot be assigned by mistake.
- CI and QEMU tests use a throwaway key made fresh for each run.
- The loader trusts a short list of public keys compiled into it. How release keys are made, kept offline and rotated is decided before the first signed release.

## SHA-256 for Fyxa WRAITH

**Status:** accepted, Dec 15, 2026. Implements [WRAITH.md §4](WRAITH.md) (build order step 5a).

### What is needed

WRAITH's list of known bad files is keyed by SHA-256, because public malware hash lists use SHA-256 and a SHA-512 list could never import them (a hash can't be converted without the original file). Monocypher has SHA-512 and BLAKE2b but not SHA-256. WRAITH is Rust `no_std` user space, not the C loader.

### Choice

**RustCrypto [`sha2`](https://github.com/RustCrypto/hashes) 0.11.3**, pinned exactly (`=0.11.3`) in `rust/wraith/Cargo.toml`, with default features off. WRAITH only wraps it (`rust/wraith/src/sha256.rs`); it writes no hashing code of its own.

| Goal | How it is met |
| --- | --- |
| Secure | Widely used and reviewed; the RustCrypto hashes are tested upstream against the NIST vectors. `make test-wraith` checks the FIPS 180-2 examples (empty, `abc`, the 448-bit message, one million `a`) on every CI run, so a broken or changed copy fails the build. |
| No home-made crypto | We write no primitives, same rule as for Monocypher. |
| Small | `no_std`, no allocator (the `alloc` and `oid` features are off). The crates it uses are about 2.4 MB of source, over half of it `typenum` type definitions that compile to nothing. |
| Fast | Uses the CPU's SHA instructions when present (checked once at run time) and plain Rust otherwise. |
| Private and anonymous | Pure computation: no network, files, clock or telemetry. |
| Easy for users | SHA-256 is built into Windows (`certutil -hashfile FILE SHA256`, `Get-FileHash`) and Linux (`sha256sum`), so anyone can check a file against a detection by hand. |

### What it brings in

All are RustCrypto or long-standing Rust ecosystem crates, all licensed **MIT OR Apache-2.0** (no obligations beyond keeping the notices):

| Crate | Version | Why |
| --- | --- | --- |
| `sha2` | 0.11.3 | SHA-256 itself |
| `digest` | 0.11.3 | The common hash interface |
| `block-buffer` | 0.12.2 | Buffers partial 64-byte blocks |
| `crypto-common` | 0.2.2 | Shared types |
| `hybrid-array` | 0.4.16 | Fixed-size arrays without an allocator |
| `typenum` | 1.20.1 | Sizes as types, used by `hybrid-array` |
| `cpufeatures` | 0.3.2 | Detects SHA instructions; has a small build script |
| `cfg-if` | 1.0.5 | Compile-time switches |
| `libc` | 0.2.191 | Listed in `Cargo.lock` but used only by `cpufeatures` on ARM and LoongArch Linux; never built for x86-64 |

These are the first crates.io dependencies in the Rust workspace. The kernel crate still has none.

### How it is pinned

- `Cargo.lock` is committed and every build uses `--locked`. The lock file holds each crate's exact version and SHA-256 checksum, and Cargo refuses a download that does not match, so a changed upstream copy cannot slip in.
- **Not vendored, for now.** `cargo vendor` copies every platform's dependencies: 9.1 MB, of which 6.7 MB is `libc`, which x86-64 builds never use. That is too much unused code to keep in the repository. Builds download the eight crates above once (CI already has network access). Revisit if the project needs fully offline builds; the plan then is a vendored copy with `libc` replaced by an empty stub.
- To update: change the exact version, run `cargo update -p sha2 --precise <version>`, list every crate whose version changed with its licence in the PR, run `make test-wraith`. No other changes in the same PR.

### Options not chosen

- **Writing our own SHA-256.** Against "no home-made primitives".
- **SHA-512 from Monocypher for WRAITH too.** No new code, but it would close the door on public SHA-256 malware lists for good.
- **A vendored C SHA-256** next to Monocypher. No audited, maintained single-file option better than `sha2`, and it would need an FFI wrapper in `no_std` Rust.
