#!/bin/sh
# QEMU/OVMF test: the live disc's boot files with Secure Boot on.
#
# Usage: test-live-secure-boot.sh SIGN_TOOL WORK_DIR KERNEL_ELF
#
# WORK_DIR must hold BOOTX64.EFI: a loader that trusts WORK_DIR/release.pub
# for boot manifests but is built WITHOUT --require-signed, so every refusal
# below comes from Secure Boot being on. The loader is signed for Secure
# Boot here with the OVMF test key ("snakeoil", shipped with Debian and
# Ubuntu's ovmf package for tests). That key is public and only enrolled in
# OVMF's test variables; it never signs anything that ships.
#
# The boot files sit in a FAT image laid out like the live disc's
# (EFI/BOOT/BOOTX64.EFI, EFI/STARSTRUCK/starstruck.conf, kernel.elf, and
# boot.manifest), attached as a read-only USB stick on an xHCI controller.
# See docs/security/LIVE_DISC_SIGNING.md.
set -eu

TOOL=$1
WORK=$2
KERNEL=$3
LOG=$WORK/debug.log
KPATH='\EFI\STARSTRUCK\kernel.elf'

need() { command -v "$1" >/dev/null 2>&1 || { echo "$1 is needed (package: $2)"; exit 1; }; }
need sbsign sbsigntool
need sbverify sbsigntool
need mkfs.vfat dosfstools
need mcopy mtools
need qemu-system-x86_64 qemu-system-x86

OVMF_CODE=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd
OVMF_VARS=/usr/share/OVMF/OVMF_VARS_4M.snakeoil.fd
SB_KEY=/usr/share/ovmf/PkKek-1-snakeoil.key
SB_CERT=/usr/share/ovmf/PkKek-1-snakeoil.pem
for f in "$OVMF_CODE" "$OVMF_VARS" "$SB_KEY" "$SB_CERT"; do
    [ -f "$f" ] || { echo "missing $f (package: ovmf)"; exit 1; }
done

# The packaged test key is stored with the well-known passphrase
# "snakeoil"; sbsign needs it unlocked, so unlock a copy in the work folder.
openssl pkey -in "$SB_KEY" -passin pass:snakeoil -out "$WORK/secure-boot-test.key"
SB_KEY=$WORK/secure-boot-test.key

# The live disc's own menu, with a short wait.
sed 's/^timeout=.*/timeout=1/' boot/live/starstruck-live.conf > "$WORK/starstruck.conf"
cp "$KERNEL" "$WORK/kernel.elf"
cp "$KERNEL" "$WORK/kernel-tampered.elf"
size=$(wc -c < "$WORK/kernel-tampered.elf")
offset=$((size / 2))
byte=$(dd if="$WORK/kernel-tampered.elf" bs=1 skip=$offset count=1 status=none | od -An -tu1 | tr -d ' ')
printf "$(printf '\\%03o' $(( (byte + 1) % 256 )))" |
    dd of="$WORK/kernel-tampered.elf" bs=1 seek=$offset conv=notrunc status=none
cmp -s "$WORK/kernel.elf" "$WORK/kernel-tampered.elf" && { echo "tampered kernel is unchanged"; exit 1; }

# Sign the boot files the way a release does (scripts/sign-live-boot.sh).
scripts/sign-live-boot.sh --tool "$TOOL" --key "$WORK/release.key" \
    --public "$WORK/release.pub" --svn 1 --release 1 \
    --loader "$WORK/BOOTX64.EFI" --kernel "$WORK/kernel.elf" \
    --secure-boot-key "$SB_KEY" --secure-boot-cert "$SB_CERT" \
    --out "$WORK/signed" >/dev/null
[ -f "$WORK/signed/BOOTX64.EFI" ] && [ -f "$WORK/signed/boot.manifest" ] ||
    { echo "signing did not produce both files"; exit 1; }
sbverify --cert "$SB_CERT" "$WORK/signed/BOOTX64.EFI" >/dev/null 2>&1 ||
    { echo "signed loader does not verify on the host"; exit 1; }
if sbverify --cert "$SB_CERT" "$WORK/BOOTX64.EFI" >/dev/null 2>&1; then
    echo "unsigned loader verifies on the host"; exit 1
fi

make_stick() { # STICK LOADER KERNEL MANIFEST_OR_none
    stick=$1
    rm -f "$stick"
    truncate -s 16M "$stick"
    mkfs.vfat -n STARSTRUCK "$stick" >/dev/null
    mmd -i "$stick" ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK
    mcopy -i "$stick" "$2" ::/EFI/BOOT/BOOTX64.EFI
    mcopy -i "$stick" "$WORK/starstruck.conf" ::/EFI/STARSTRUCK/starstruck.conf
    mcopy -i "$stick" "$WORK/$3" ::/EFI/STARSTRUCK/kernel.elf
    if [ "$4" != none ]; then
        mcopy -i "$stick" "$4" ::/EFI/STARSTRUCK/boot.manifest
    fi
}

# Boot STICK read-only on xHCI with Secure Boot on. Stops when the log shows
# STOP, or after LIMIT half-seconds.
run_stick() { # STICK STOP LIMIT
    rm -f "$LOG" "$WORK/vars.fd"
    cp "$OVMF_VARS" "$WORK/vars.fd"
    : > "$LOG"
    qemu-system-x86_64 -cpu max -machine q35,smm=on -m 256 \
        -global driver=cfi.pflash01,property=secure,value=on \
        -drive if=pflash,format=raw,unit=0,readonly=on,file="$OVMF_CODE" \
        -drive if=pflash,format=raw,unit=1,file="$WORK/vars.fd" \
        -device qemu-xhci,id=xhci \
        -drive if=none,id=stick,format=raw,readonly=on,file="$1" \
        -device usb-storage,bus=xhci.0,drive=stick \
        -display none -serial none -monitor none \
        -debugcon file:"$LOG" -global isa-debugcon.iobase=0xe9 \
        -no-reboot -no-shutdown &
    qemu=$!
    waited=0
    while [ $waited -lt "$3" ]; do
        grep -aq "$2" "$LOG" && break
        sleep 0.5
        waited=$((waited + 1))
    done
    kill $qemu 2>/dev/null || true
    wait $qemu 2>/dev/null || true
}

ENTERED="STARSTRUCK UEFI: application entered"
STAGED="STARSTRUCK UEFI: kernel image segments staged successfully"
EXITED="STARSTRUCK UEFI: ExitBootServices succeeded"
DECIDED="kernel refused\|$EXITED\|safe diagnostic fallback"

boot_case() { # NAME LOADER KERNEL MANIFEST_OR_none EXPECT [FORBID]
    name=$1 expect=$5 forbid=${6:-}
    stick=$WORK/stick-$name.img
    make_stick "$stick" "$2" "$3" "$4"
    before=$(sha256sum "$stick" | cut -d' ' -f1)
    run_stick "$stick" "$DECIDED" 120
    after=$(sha256sum "$stick" | cut -d' ' -f1)
    [ "$before" = "$after" ] || { echo "live secure boot case '$name': the stick changed"; exit 1; }
    grep -aq "STARSTRUCK UEFI: Secure Boot is on" "$LOG" ||
        { echo "live secure boot case '$name': Secure Boot was not on"; cat "$LOG"; exit 1; }
    if ! grep -aq "$expect" "$LOG"; then
        echo "live secure boot case '$name': missing \"$expect\""; cat "$LOG"; exit 1
    fi
    if [ -n "$forbid" ] && grep -aq "$forbid" "$LOG"; then
        echo "live secure boot case '$name': unexpected \"$forbid\""; cat "$LOG"; exit 1
    fi
    echo "live secure boot case '$name' passed"
}

SIGNED=$WORK/signed/BOOTX64.EFI
MANIFEST=$WORK/signed/boot.manifest

# Everything signed: the live entry starts and the loader hands over to the
# kernel. The loader is not built to require signatures, so verifying here
# and refusing below happen because Secure Boot is on.
boot_case signed "$SIGNED" kernel.elf "$MANIFEST" \
    "STARSTRUCK UEFI: boot signature verified; security version: 1" \
    "safe diagnostic fallback"
for marker in "STARSTRUCK UEFI: start entry selected: Try StarstruckOS now (live)" "$STAGED" "$EXITED"; do
    grep -aq "$marker" "$LOG" || { echo "signed case: missing \"$marker\""; cat "$LOG"; exit 1; }
done

boot_case tampered-kernel "$SIGNED" kernel-tampered.elf "$MANIFEST" \
    "boot signature check failed: kernel file does not match the boot manifest; kernel refused" "$STAGED"
boot_case no-manifest "$SIGNED" kernel.elf none \
    "boot signature check failed: no boot manifest found; kernel refused" "$STAGED"

# The firmware itself refuses a loader that is not signed for Secure Boot:
# it never starts, so it never writes a line.
stick=$WORK/stick-unsigned.img
make_stick "$stick" "$WORK/BOOTX64.EFI" kernel.elf "$MANIFEST"
run_stick "$stick" "$ENTERED" 40
if grep -aq "$ENTERED" "$LOG"; then
    echo "live secure boot case 'unsigned-loader': the firmware started an unsigned loader"; cat "$LOG"; exit 1
fi
echo "live secure boot case 'unsigned-loader' passed"
echo "QEMU/OVMF live disc Secure Boot tests passed."
