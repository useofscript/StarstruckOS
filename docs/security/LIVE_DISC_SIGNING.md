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
database ("db"). Most PCs come with Microsoft's keys only.

**Decision (December 23, 2026, Script): owners add the StarstruckOS key
themselves.** No Microsoft signing and no outside accounts. The other two
ways are kept below for the record:

- *A loader signed through Microsoft* (shim, like most Linux distributions)
  would let every PC accept the disc with no setup, but needs an outside
  account and Microsoft's review. Not chosen.
- *Secure Boot off* still works: the disc starts and shows UNVERIFIED when
  its files don't check out. Fine for trying it; no protection against a
  changed stick.

### Owner steps: add the StarstruckOS key

You do this once per PC. Windows and anything else already on the PC keep
working, because the PC's existing keys stay.

1. Plug in the StarstruckOS USB stick (or put in the disc).
2. Restart the PC and open its firmware setup. The key is often F2, F10,
   F12, Del or Esc right after power on; the PC maker's manual says which.
3. Find the **Secure Boot** page (often under Security or Boot).
4. Choose the option to add a key to the allowed list. Makers call it
   things like **Enroll key from file**, **Append db**, **Add trusted
   certificate** or **Manage keys > db > Add**. Some PCs first need Secure
   Boot set to **Custom** mode; don't pick anything that deletes or resets
   keys.
5. Pick the file `EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer` on the
   stick.
6. Save, make sure Secure Boot is **On**, and restart from the stick.

If the boot menu shows, the PC now trusts StarstruckOS. To undo it, remove
that one key from the same Secure Boot page.

The certificate is public, so adding it hides nothing; what keeps people
safe is that only the release machine holds the private key.

For trying the owner steps in QEMU by hand: copy `OVMF_VARS_4M.fd`, add the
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
   (`EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer`) for the owner steps.
3. Run `make test-iso` against a signed image once 1 is in, so both live
   boots (DVD and USB) also pass with Secure Boot on.

Until then, `make iso` builds an unsigned disc, and Secure Boot must stay
off to start it (as live-image.md says).

## Still to do

- The release's own Secure Boot certificate (made on the release machine,
  not in CI) and its file on the disc (Kernel core, item 2 above).
- Showing the owner steps where people will see them (the disc's
  README.TXT, the website), with a picture of a typical Secure Boot page.
- Checking the manifest's security version against a stored minimum needs
  Storage's protected area; on a live disc there is none, so the loader's
  built-in minimum is what applies.
