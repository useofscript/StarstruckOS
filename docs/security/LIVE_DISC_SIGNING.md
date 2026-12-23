# Signing the live disc and Secure Boot

Stage L5 of the live disc ([live-image.md](../architecture/live-image.md)).
This page says how the disc's boot files get signed, how Secure Boot checks
them, how a PC learns to trust StarstruckOS, and what is still missing.

Tools: `scripts/sign-live-boot.sh` (signing) and `make test-live-secure-boot`
(QEMU test, CI step "Boot the live disc's boot files with Secure Boot on").

## In short

- Two separate signatures protect the disc:
  1. **Secure Boot signature on the loader** (`EFI/BOOT/BOOTX64.EFI`). The
     PC's firmware checks it before it runs the loader. An unsigned or
     changed loader never starts.
  2. **Signed boot manifest** (`EFI/STARSTRUCK/boot.manifest`) for the
     kernel. The loader checks it before it starts the kernel
     ([BOOT_MANIFEST.md](BOOT_MANIFEST.md)). With Secure Boot on, a missing,
     changed or wrongly signed manifest refuses the kernel.
- Together they mean a USB stick changed on another computer is refused
  before any of its code runs, as long as Secure Boot is on and the PC
  trusts the StarstruckOS Secure Boot key.
- With Secure Boot off, the disc still starts and shows **UNVERIFIED** when
  the files don't check out, exactly like an installed system.

## Signing the boot files

```sh
scripts/sign-live-boot.sh --tool build/starstruck-boot-sign \
    --key release.key --public release.pub --svn 1 --release 1 \
    --loader build/BOOTX64.EFI --kernel build/kernel.elf \
    --secure-boot-key db.key --secure-boot-cert db.pem \
    --out build/live-signed
```

It writes `boot.manifest` (checked back with the public key before it is
kept) and `BOOTX64.EFI` signed with `sbsign` (checked back with
`sbverify`). Without the two `--secure-boot-*` options it signs only the
manifest and copies the loader unchanged. It never overwrites an existing
output folder.

The keys are never in the repository:

| Key | Kind | Used for | Kept |
|---|---|---|---|
| Release key | Ed25519 (Monocypher) | `boot.manifest`; listed in the signed key list ([KEY_LIST.md](KEY_LIST.md)) and built into the loader | offline, release machine only |
| Secure Boot key | RSA-2048 X.509 (what UEFI firmware accepts) | Authenticode signature on `BOOTX64.EFI` | offline, release machine only |

Tests and CI make throwaway release keys for every run, and use the OVMF
"snakeoil" test key for Secure Boot. That key ships publicly with Debian and
Ubuntu's `ovmf` package, is trusted only by OVMF's test variables, and never
signs anything that ships.

## What the QEMU test proves

`make test-live-secure-boot` builds a loader that trusts a throwaway release
key but is **not** built to require signatures, signs the live disc's boot
files, and starts them from a **read-only USB stick** under OVMF with Secure
Boot on (`OVMF_CODE_4M.secboot.fd` with `OVMF_VARS_4M.snakeoil.fd`, SMM on).

| Case | Result |
|---|---|
| Everything signed | Secure Boot on, live entry chosen, signature verified, kernel started (ExitBootServices) |
| Kernel changed by one byte | kernel refused |
| No boot manifest | kernel refused |
| Loader not signed for Secure Boot | the firmware never starts it |

Each case also checks that the stick was not changed. Because the loader
does not require signatures on its own, the refusals prove that Secure Boot
being on is what makes it strict.

Testing this found a loader bug: OVMF with Secure Boot lists memory out of
order, and the loader refused that. PR #391 sorts the list first.

## How a PC learns to trust StarstruckOS

A PC's firmware only runs loaders signed by a key in its Secure Boot
database ("db"). Most PCs come with Microsoft's keys only. There are three
ways, and picking one is a project decision, not a code change:

1. **The owner adds the StarstruckOS key** (works today, no outside help).
   The disc carries the public certificate (`StarstruckOS-SecureBoot.cer`,
   DER format). In the PC's firmware setup the owner opens the Secure Boot
   page, chooses something like "Enroll key from file" or "Append db", and
   picks that file from the USB stick. Menus differ by maker; some PCs need
   "Custom" or "Setup" mode first. Microsoft's keys stay, so Windows keeps
   working. The certificate is public, so this hides nothing; what keeps
   people safe is that only the release machine holds the private key.
2. **A loader signed through Microsoft** (shim, like most Linux
   distributions). Every PC would accept the disc with no setup, but it
   needs an outside account, Microsoft's review and a shim build. That is
   outside the repository and needs Script's decision first.
3. **Secure Boot off.** The disc starts, and shows UNVERIFIED when its files
   don't check out. Fine for trying it; no protection against a changed
   stick.

For trying option 1 in QEMU by hand: copy `OVMF_VARS_4M.fd`, add the
certificate to its db with `virt-fw-vars` (package `python3-virt-firmware`,
`--add-db <owner-guid> cert.pem --secure-boot`), then boot
`OVMF_CODE_4M.secboot.fd` with `-machine q35,smm=on` and
`-global driver=cfi.pflash01,property=secure,value=on`. CI uses the snakeoil
variables instead, which already have a key enrolled.

## What Kernel core needs to do (image build)

These change how the disc is built, so they belong to Kernel core:

1. `scripts/build-iso.sh` / `make iso`: take an optional `boot.manifest` and
   put it at `EFI/STARSTRUCK/boot.manifest` in the boot partition, and take
   the loader from `sign-live-boot.sh`'s output when a release signs it.
2. Put the public Secure Boot certificate on the disc
   (`EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer`) for option 1.
3. Run `make test-iso` against a signed image once 1 is in, so both live
   boots (DVD and USB) also pass with Secure Boot on.

Until then, `make iso` builds an unsigned disc, and Secure Boot must stay
off to start it (as live-image.md says).

## Still to do

- The release's own Secure Boot certificate (made on the release machine,
  not in CI) and the choice between options 1 and 2 above.
- Checking the manifest's security version against a stored minimum needs
  Storage's protected area; on a live disc there is none, so the loader's
  built-in minimum is what applies.
