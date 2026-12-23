#!/bin/sh
# Build the StarstruckOS live disc image: one .iso file that starts in UEFI
# mode from a DVD-R (El Torito) and also from a USB stick written with dd
# (GPT with an EFI System Partition). See docs/architecture/live-image.md.
#
# Usage: build-iso.sh [--manifest boot.manifest] [--secure-boot-cert CERT]
#            BOOTX64.EFI starstruck.conf kernel.elf README.TXT OUT.iso WORKDIR
#
# A signed release passes the loader and boot.manifest that
# scripts/sign-live-boot.sh wrote, and the PUBLIC Secure Boot certificate
# (PEM or DER) that owners add to their PC's firmware. They land at
# EFI/STARSTRUCK/boot.manifest and EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer
# (DER). See docs/security/LIVE_DISC_SIGNING.md. Private keys never go on the
# disc: any input that holds one is refused, and the finished image is
# checked for one too.
#
# The boot files live in one small FAT image. The DVD's El Torito entry and
# the USB stick's GPT partition both point at that same image, so the files
# are stored once and the loader finds them the same way it does on a disk.
set -eu

usage() {
    echo "usage: $0 [--manifest boot.manifest] [--secure-boot-cert CERT] BOOTX64.EFI starstruck.conf kernel.elf README.TXT OUT.iso WORKDIR" >&2
    exit 2
}

manifest= cert=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --manifest) [ "$#" -ge 2 ] || usage; manifest=$2; shift 2 ;;
        --secure-boot-cert) [ "$#" -ge 2 ] || usage; cert=$2; shift 2 ;;
        --*) usage ;;
        *) break ;;
    esac
done
[ "$#" -eq 6 ] || usage

loader=$1
conf=$2
kernel=$3
readme=$4
out=$5
work=$6

for tool in mkfs.vfat mmd mcopy xorriso; do
    command -v "$tool" >/dev/null 2>&1 || { echo "$tool is needed to build the ISO" >&2; exit 1; }
done
for file in "$loader" "$conf" "$kernel" "$readme" ${manifest:+"$manifest"} ${cert:+"$cert"}; do
    [ -f "$file" ] || { echo "missing input: $file" >&2; exit 1; }
    # A PEM private key of any kind never goes on the disc.
    if grep -aq -e "PRIVATE KEY-----" "$file"; then
        echo "refusing $file: it holds a private key" >&2
        exit 1
    fi
done
if [ -n "$cert" ]; then
    command -v openssl >/dev/null 2>&1 || { echo "openssl is needed to check the certificate" >&2; exit 1; }
fi

# Only ever clear the two files this script makes in its own work folder.
case "$work" in
    ""|/|.|..) echo "refusing work folder '$work'" >&2; exit 1 ;;
esac
mkdir -p "$work/root"
esp="$work/efiboot.img"
cert_der="$work/StarstruckOS-SecureBoot.cer"
rm -f "$esp" "$work/root/README.TXT" "$cert_der"

# The certificate must be a real X.509 certificate (PEM or DER); it is
# stored as DER, the form firmware "enroll from file" pages accept.
if [ -n "$cert" ]; then
    openssl x509 -in "$cert" -outform DER -out "$cert_der" 2>/dev/null ||
        openssl x509 -inform DER -in "$cert" -outform DER -out "$cert_der" 2>/dev/null ||
        { echo "not an X.509 certificate: $cert" >&2; exit 1; }
fi

# Size the FAT image to the files plus a little room for FAT tables and
# directories, rounded up to whole MiB, at least 4 MiB. No spare space is
# kept: the disc is read-only and nothing is ever written to this image.
bytes=$(( $(wc -c < "$loader") + $(wc -c < "$conf") + $(wc -c < "$kernel") + 65536 ))
mib=$(( (bytes * 11 / 10 + 1048575) / 1048576 + 1 ))
[ "$mib" -lt 4 ] && mib=4
truncate -s "${mib}M" "$esp"
mkfs.vfat -i 53545234 -n STARSTRUCK "$esp" >/dev/null
mmd -i "$esp" ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK
mcopy -i "$esp" "$loader" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$esp" "$conf" ::/EFI/STARSTRUCK/starstruck.conf
mcopy -i "$esp" "$kernel" ::/EFI/STARSTRUCK/kernel.elf
if [ -n "$manifest" ]; then
    mcopy -i "$esp" "$manifest" ::/EFI/STARSTRUCK/boot.manifest
fi
if [ -n "$cert" ]; then
    mmd -i "$esp" ::/EFI/STARSTRUCK/keys
    mcopy -i "$esp" "$cert_der" ::/EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer
fi

# The ISO 9660 part only holds a short readme for people who open the disc
# on another computer. A fixed date keeps the ISO's own timestamps steady.
cp "$readme" "$work/root/README.TXT"
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1767225600}
export SOURCE_DATE_EPOCH

rm -f "$out"
xorriso -as mkisofs \
    -quiet \
    -iso-level 3 \
    -volid STARSTRUCKOS \
    -appid "StarstruckOS live disc" \
    -publisher "StarstruckOS" \
    -J -joliet-long -R \
    -partition_offset 16 \
    -append_partition 2 C12A7328-F81F-11D2-BA4B-00A0C93EC93B "$esp" \
    -appended_part_as_gpt \
    -e --interval:appended_partition_2:all:: \
    -no-emul-boot \
    -o "$out" \
    "$work/root"

if grep -aq -e "PRIVATE KEY-----" "$out"; then
    rm -f "$out"
    echo "the finished image held a private key; removed it" >&2
    exit 1
fi

size=$(wc -c < "$out")
signed="unsigned"
[ -n "$manifest" ] && signed="signed boot manifest"
[ -n "$cert" ] && signed="$signed, Secure Boot certificate"
echo "Built $out: $size bytes ($(( (size + 1048575) / 1048576 )) MiB); boot files ${mib} MiB; $signed."
