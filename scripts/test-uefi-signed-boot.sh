#!/bin/sh
# QEMU/OVMF tests for the loader's boot signature check.
#
# Usage: test-uefi-signed-boot.sh SIGN_TOOL WORK_DIR KERNEL_ELF
#
# WORK_DIR must hold BOOTX64.EFI (a loader built with test.pub as its only
# trusted key, --require-signed and --minimum-svn 5) and the throwaway key
# pairs test.key/test.pub and other.key/other.pub. Keys are made fresh for
# every run and never leave the build directory.
#
# Each case boots once and stops as soon as the loader has decided.
set -eu

TOOL=$1
WORK=$2
KERNEL=$3
ESP=$WORK/esp.img
LOG=$WORK/debug.log
KPATH='\EFI\STARSTRUCK\kernel.elf'

OVMF_CODE=$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_CODE_4M.fd' -o -name 'OVMF_CODE.fd' \) | sort | head -n 1)
[ -n "$OVMF_CODE" ] || { echo "OVMF code image not found"; exit 1; }
case "$OVMF_CODE" in
    *4M*) OVMF_VARS=$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS_4M.fd' | head -n 1) ;;
    *) OVMF_VARS=$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS.fd' | head -n 1) ;;
esac
[ -n "$OVMF_VARS" ] || { echo "OVMF variables image not found"; exit 1; }

# Shorter menu wait than the default configuration, same entries.
sed 's/^timeout=.*/timeout=1/' boot/uefi/starstruck.conf > "$WORK/starstruck.conf"

cp "$KERNEL" "$WORK/kernel.elf"
cp "$KERNEL" "$WORK/kernel-tampered.elf"
# Change one byte in the middle of the kernel, keeping its size.
size=$(wc -c < "$WORK/kernel-tampered.elf")
offset=$((size / 2))
byte=$(dd if="$WORK/kernel-tampered.elf" bs=1 skip=$offset count=1 status=none | od -An -tu1 | tr -d ' ')
printf "$(printf '\\%03o' $(( (byte + 1) % 256 )))" |
    dd of="$WORK/kernel-tampered.elf" bs=1 seek=$offset conv=notrunc status=none
cmp -s "$WORK/kernel.elf" "$WORK/kernel-tampered.elf" && { echo "tampered kernel is unchanged"; exit 1; }

sign() { # OUT KEY SVN PATH
    "$TOOL" sign "$WORK/$2.key" "$WORK/$1" --svn "$3" --release 1 \
        --image kernel "$4" "$WORK/kernel.elf"
}
sign good.manifest test 5 "$KPATH"
sign newer.manifest test 9 "$KPATH"
sign rollback.manifest test 4 "$KPATH"
sign other-key.manifest other 5 "$KPATH"
sign not-listed.manifest test 5 '\EFI\STARSTRUCK\other.elf'
"$TOOL" verify "$WORK/test.pub" "$WORK/good.manifest" --minimum-svn 5 >/dev/null
# Change one signed byte (release id) after signing.
cp "$WORK/good.manifest" "$WORK/edited.manifest"
printf '\377' | dd of="$WORK/edited.manifest" bs=1 seek=40 conv=notrunc status=none
if "$TOOL" verify "$WORK/test.pub" "$WORK/edited.manifest" >/dev/null 2>&1; then
    echo "edited manifest still verifies on the host"; exit 1
fi

boot_case() { # NAME KERNEL_FILE MANIFEST_FILE_OR_none EXPECT [FORBID]
    name=$1 kernel=$2 manifest=$3 expect=$4 forbid=${5:-}
    rm -f "$ESP" "$LOG" "$WORK/OVMF_VARS.fd"
    cp "$OVMF_VARS" "$WORK/OVMF_VARS.fd"
    truncate -s 64M "$ESP"
    mkfs.vfat "$ESP" >/dev/null
    mmd -i "$ESP" ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK
    mcopy -i "$ESP" "$WORK/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
    mcopy -i "$ESP" "$WORK/starstruck.conf" ::/EFI/STARSTRUCK/starstruck.conf
    mcopy -i "$ESP" "$WORK/$kernel" ::/EFI/STARSTRUCK/kernel.elf
    if [ "$manifest" != none ]; then
        mcopy -i "$ESP" "$WORK/$manifest" ::/EFI/STARSTRUCK/boot.manifest
    fi
    : > "$LOG"
    qemu-system-x86_64 -cpu max -machine q35 -m 256 \
        -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
        -drive if=pflash,format=raw,file="$WORK/OVMF_VARS.fd" \
        -drive format=raw,file="$ESP" \
        -display none -serial none -monitor none \
        -debugcon file:"$LOG" -global isa-debugcon.iobase=0xe9 \
        -no-reboot -no-shutdown &
    qemu=$!
    waited=0
    while [ $waited -lt 60 ]; do
        if grep -aq "kernel refused\|kernel image segments staged successfully" "$LOG"; then
            break
        fi
        sleep 0.5
        waited=$((waited + 1))
    done
    kill $qemu 2>/dev/null || true
    wait $qemu 2>/dev/null || true
    if ! grep -aq "$expect" "$LOG"; then
        echo "signed boot case '$name': missing \"$expect\""; cat "$LOG"; exit 1
    fi
    if [ -n "$forbid" ] && grep -aq "$forbid" "$LOG"; then
        echo "signed boot case '$name': unexpected \"$forbid\""; cat "$LOG"; exit 1
    fi
    grep -aq "STARSTRUCK UEFI: this loader requires signed kernels" "$LOG" || {
        echo "signed boot case '$name': enforcement marker missing"; cat "$LOG"; exit 1; }
    echo "signed boot case '$name' passed"
}

STAGED="STARSTRUCK UEFI: kernel image segments staged successfully"
boot_case valid kernel.elf good.manifest \
    "STARSTRUCK UEFI: boot signature verified; security version: 5"
grep -aq "$STAGED" "$LOG" || { echo "valid kernel was not staged"; cat "$LOG"; exit 1; }
boot_case newer kernel.elf newer.manifest \
    "STARSTRUCK UEFI: boot signature verified; security version: 9"
boot_case tampered-kernel kernel-tampered.elf good.manifest \
    "boot signature check failed: kernel file does not match the boot manifest; kernel refused" "$STAGED"
boot_case other-key kernel.elf other-key.manifest \
    "boot signature check failed: boot manifest is signed with an unknown key; kernel refused" "$STAGED"
boot_case edited-manifest kernel.elf edited.manifest \
    "boot signature check failed: boot manifest signature is invalid; kernel refused" "$STAGED"
boot_case rollback kernel.elf rollback.manifest \
    "boot signature check failed: boot manifest is older than the minimum allowed version; kernel refused" "$STAGED"
boot_case not-listed kernel.elf not-listed.manifest \
    "boot signature check failed: kernel is not listed in the boot manifest; kernel refused" "$STAGED"
boot_case missing-manifest kernel.elf none \
    "boot signature check failed: no boot manifest found; kernel refused" "$STAGED"
echo "QEMU/OVMF signed boot tests passed."
