#!/bin/sh
# Sign the boot files that go on the live disc (DVD or USB stick).
#
# Usage:
#   sign-live-boot.sh --tool SIGN_TOOL --key MANIFEST_SECRET --public MANIFEST_PUBLIC
#       --svn N --release N --loader BOOTX64.EFI --kernel kernel.elf
#       [--secure-boot-key KEY.pem --secure-boot-cert CERT.pem] --out DIR
#
# Writes into DIR (which must not exist yet):
#   boot.manifest  the signed boot manifest for the kernel at
#                  \EFI\STARSTRUCK\kernel.elf (docs/security/BOOT_MANIFEST.md),
#                  checked back with the public key before it is kept;
#   BOOTX64.EFI    the loader, signed for UEFI Secure Boot when a Secure Boot
#                  key and certificate are given (sbsign), else copied as is.
#
# The files go on the disc's boot partition as EFI/STARSTRUCK/boot.manifest
# and EFI/BOOT/BOOTX64.EFI. Keys are never kept in the repository: a release
# passes its own, tests make throwaway ones. See
# docs/security/LIVE_DISC_SIGNING.md.
set -eu

usage() {
    sed -n '3,9p' "$0" >&2
    exit 2
}

tool= key= public= svn= release= loader= kernel= sbkey= sbcert= out=
while [ "$#" -gt 0 ]; do
    [ "$#" -ge 2 ] || usage
    case "$1" in
        --tool) tool=$2 ;;
        --key) key=$2 ;;
        --public) public=$2 ;;
        --svn) svn=$2 ;;
        --release) release=$2 ;;
        --loader) loader=$2 ;;
        --kernel) kernel=$2 ;;
        --secure-boot-key) sbkey=$2 ;;
        --secure-boot-cert) sbcert=$2 ;;
        --out) out=$2 ;;
        *) usage ;;
    esac
    shift 2
done
for v in "$tool" "$key" "$public" "$svn" "$release" "$loader" "$kernel" "$out"; do
    [ -n "$v" ] || usage
done
if [ -n "$sbkey" ] || [ -n "$sbcert" ]; then
    [ -n "$sbkey" ] && [ -n "$sbcert" ] || { echo "give both --secure-boot-key and --secure-boot-cert" >&2; exit 2; }
fi
for f in "$tool" "$key" "$public" "$loader" "$kernel"; do
    [ -f "$f" ] || { echo "missing file: $f" >&2; exit 1; }
done
case "$out" in
    ""|/|.|..) echo "refusing output folder '$out'" >&2; exit 1 ;;
esac
[ -e "$out" ] && { echo "output folder already exists: $out" >&2; exit 1; }
mkdir -p "$out"

"$tool" sign "$key" "$out/boot.manifest" --svn "$svn" --release "$release" \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' "$kernel"
"$tool" verify "$public" "$out/boot.manifest" --minimum-svn "$svn" >/dev/null ||
    { echo "the new boot manifest does not verify" >&2; rm -f "$out/boot.manifest"; exit 1; }

if [ -n "$sbkey" ]; then
    command -v sbsign >/dev/null 2>&1 || { echo "sbsign is needed (package: sbsigntool)" >&2; exit 1; }
    sbsign --key "$sbkey" --cert "$sbcert" --output "$out/BOOTX64.EFI" "$loader" >/dev/null 2>&1 ||
        { echo "sbsign could not sign the loader" >&2; exit 1; }
    sbverify --cert "$sbcert" "$out/BOOTX64.EFI" >/dev/null 2>&1 ||
        { echo "the signed loader does not verify" >&2; exit 1; }
    echo "Signed the loader for Secure Boot and the kernel's boot manifest (security version $svn)."
else
    cp "$loader" "$out/BOOTX64.EFI"
    echo "Signed the kernel's boot manifest (security version $svn); the loader is not signed for Secure Boot."
fi
