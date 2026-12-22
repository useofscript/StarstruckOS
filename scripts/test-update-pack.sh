#!/bin/sh
# Builds update bundles with starstruck-boot-sign and checks that the
# updater's rules accept good bundles and refuse bad ones.
# Usage: scripts/test-update-pack.sh TOOL WORK_DIR
# Throwaway keys only; nothing here is a real release key.
set -eu

TOOL=$1
WORK=$2
ISSUED=1800000000
NOW=$((ISSUED + 3600))
failures=0

rm -rf -- "${WORK:?}"
mkdir -p "$WORK"

pass() { printf 'update pack case %s passed\n' "$1"; }
bad() { printf 'FAIL: update pack case %s\n' "$1" >&2; failures=$((failures + 1)); }

# expect_ok NAME CMD...  /  expect_fail NAME WANTED_TEXT CMD...
expect_ok() {
    name=$1; shift
    if "$@" >"$WORK/out.txt" 2>&1; then pass "$name"; else cat "$WORK/out.txt" >&2; bad "$name"; fi
}
expect_fail() {
    name=$1; want=$2; shift 2
    if "$@" >"$WORK/out.txt" 2>&1; then
        bad "$name (was accepted)"
    elif grep -q -- "$want" "$WORK/out.txt"; then
        pass "$name"
    else
        cat "$WORK/out.txt" >&2; bad "$name (wrong reason)"
    fi
}

"$TOOL" keygen "$WORK/release.key" "$WORK/release.pub"
"$TOOL" keygen "$WORK/other.key" "$WORK/other.pub"

head -c 70000 /dev/urandom > "$WORK/kernel.elf"
head -c 3000 /dev/urandom > "$WORK/initrd.img"
head -c 200000 /dev/urandom > "$WORK/apps.img"

"$TOOL" sign "$WORK/release.key" "$WORK/boot.manifest" --svn 5 --release 100 \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' "$WORK/kernel.elf"
"$TOOL" sign "$WORK/release.key" "$WORK/boot-old.manifest" --svn 4 --release 100 \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' "$WORK/kernel.elf"

pack() {
    out=$1; shift
    "$TOOL" pack-update "$WORK/release.key" "$WORK/$out" --svn 5 --release 100 --from 90 \
        --issued "$ISSUED" --kernel "$WORK/kernel.elf" "$@"
}
verify() {
    dir=$1; shift
    "$TOOL" verify-update "$WORK/release.pub" "$WORK/$dir" "$@"
}

# --- Making bundles ---
expect_ok pack-good pack good --boot-manifest "$WORK/boot.manifest" \
    --initrd "$WORK/initrd.img" --system apps.img "$WORK/apps.img"
for f in update.manifest boot.manifest kernel.elf initrd.img apps.img; do
    [ -f "$WORK/good/$f" ] || bad "pack-good has $f"
done
cmp -s "$WORK/good/kernel.elf" "$WORK/kernel.elf" || bad "kernel copied unchanged"
expect_ok pack-minimal pack minimal --boot-manifest "$WORK/boot.manifest"
expect_fail pack-existing-dir "must not exist" pack good --boot-manifest "$WORK/boot.manifest"
expect_fail pack-boot-manifest-mismatch "boot manifest does not match" \
    pack old-bm --boot-manifest "$WORK/boot-old.manifest"
[ ! -f "$WORK/old-bm/update.manifest" ] || bad "nothing signed written on failure"
expect_fail pack-bad-name "bad bundle name" pack badname \
    --boot-manifest "$WORK/boot.manifest" --system ../escape.img "$WORK/apps.img"
expect_fail pack-upper-name "bad bundle name" pack upper \
    --boot-manifest "$WORK/boot.manifest" --system Apps.img "$WORK/apps.img"
expect_fail pack-reserved-name "bad bundle name" pack reserved \
    --boot-manifest "$WORK/boot.manifest" --system update.manifest "$WORK/apps.img"
expect_fail pack-duplicate "name used twice" pack dup \
    --boot-manifest "$WORK/boot.manifest" --system kernel.elf "$WORK/apps.img"
expect_fail pack-no-kernel-file "cannot copy" pack nokernel \
    --boot-manifest "$WORK/boot.manifest" --system x.img "$WORK/missing"
expect_fail pack-from-not-lower "must be lower" \
    "$TOOL" pack-update "$WORK/release.key" "$WORK/fromhigh" --svn 5 --release 100 --from 100 \
    --boot-manifest "$WORK/boot.manifest" --kernel "$WORK/kernel.elf"
expect_fail pack-missing-svn "required" \
    "$TOOL" pack-update "$WORK/release.key" "$WORK/nosvn" --release 100 --from 90 \
    --boot-manifest "$WORK/boot.manifest" --kernel "$WORK/kernel.elf"

# --- Checking bundles the way the updater will ---
expect_ok verify-good verify good --installed 95 --minimum-svn 4 --now "$NOW"
expect_ok verify-minimal verify minimal --installed 95 --now "$NOW"
expect_ok verify-offline verify good --installed 95 --allow-stale
expect_fail verify-other-key "not trusted" \
    "$TOOL" verify-update "$WORK/other.pub" "$WORK/good" --installed 95 --now "$NOW"
expect_fail verify-expired "expired" verify good --installed 95 --now $((ISSUED + 31 * 86400))
expect_fail verify-no-clock "clock unknown" verify good --installed 95 --now 0
expect_fail verify-same-release "not newer" verify good --installed 100 --now "$NOW"
expect_fail verify-too-old "too old to upgrade" verify good --installed 80 --now "$NOW"
expect_fail verify-rollback "below the minimum" verify good --installed 95 --minimum-svn 6 --now "$NOW"

cp -r "$WORK/good" "$WORK/tampered"
# Change byte 1000 for sure: the file is random, so writing a fixed byte
# would leave it unchanged once in 256 runs.
if [ "$(dd if="$WORK/tampered/apps.img" bs=1 skip=1000 count=1 2>/dev/null)" = x ]; then
    printf 'y' | dd of="$WORK/tampered/apps.img" bs=1 seek=1000 conv=notrunc 2>/dev/null
else
    printf 'x' | dd of="$WORK/tampered/apps.img" bs=1 seek=1000 conv=notrunc 2>/dev/null
fi
cmp -s "$WORK/good/apps.img" "$WORK/tampered/apps.img" && { echo "tamper step changed nothing"; exit 1; }
expect_fail verify-tampered-file "manifest: apps.img" verify tampered --installed 95 --now "$NOW"

cp -r "$WORK/good" "$WORK/missing-file"
rm "$WORK/missing-file/initrd.img"
expect_fail verify-missing-file "manifest: initrd.img" verify missing-file --installed 95 --now "$NOW"

cp -r "$WORK/good" "$WORK/edited-manifest"
printf '\377' | dd of="$WORK/edited-manifest/update.manifest" bs=1 seek=36 conv=notrunc 2>/dev/null
expect_fail verify-edited-manifest "signature" verify edited-manifest --installed 95 --now "$NOW"

cp -r "$WORK/good" "$WORK/swapped-bm"
cp "$WORK/boot-old.manifest" "$WORK/swapped-bm/boot.manifest"
expect_fail verify-swapped-boot-manifest "manifest: boot.manifest" \
    verify swapped-bm --installed 95 --now "$NOW"

# --- Fyxa WRAITH definitions bundles (docs/security/WRAITH.md §5) ---
# defs FILE VERSION: a definitions file with a valid "SSWD" header and some
# body bytes (the full table check is WRAITH's own, in rust/wraith).
defs() {
    python3 -c '
import struct, sys
path, version = sys.argv[1], int(sys.argv[2])
body = bytes((i * 7) & 0xFF for i in range(500))
size = 64 + len(body)
header = b"SSWD" + struct.pack("<HHQ", 1, 64, version) + bytes(32) + struct.pack("<I", size) + bytes(12)
open(path, "wb").write(header + body)
' "$1" "$2"
}
defs "$WORK/v41.defs" 41
defs "$WORK/v40.defs" 40
defs "$WORK/v0.defs" 0
printf 'not definitions at all, just text that is long enough to be a header...' > "$WORK/text.defs"

packdefs() {
    out=$1; shift
    "$TOOL" pack-definitions "$WORK/release.key" "$WORK/$out" --issued "$ISSUED" "$@"
}
expect_ok defs-pack-good packdefs defs41 --definitions "$WORK/v41.defs"
for f in update.manifest wraith.defs; do
    [ -f "$WORK/defs41/$f" ] || bad "defs-pack-good has $f"
done
[ "$(ls "$WORK/defs41" | wc -l)" -eq 2 ] || bad "defs bundle holds only two files"
expect_fail defs-pack-not-sswd "no SSWD header" packdefs notsswd --definitions "$WORK/text.defs"
expect_fail defs-pack-version-zero "version in the file is 0" packdefs v0 --definitions "$WORK/v0.defs"
expect_fail defs-pack-missing "required" packdefs nodefs

expect_ok defs-verify-good verify defs41 --definitions 40 --now "$NOW"
expect_ok defs-verify-first verify defs41 --now "$NOW"
expect_ok defs-verify-offline verify defs41 --definitions 40 --allow-stale
expect_fail defs-verify-same "not newer" verify defs41 --definitions 41 --now "$NOW"
expect_fail defs-verify-older "not newer" verify defs41 --definitions 900 --now "$NOW"
expect_fail defs-verify-expired "expired" verify defs41 --now $((ISSUED + 31 * 86400))
expect_fail defs-verify-other-key "not trusted" \
    "$TOOL" verify-update "$WORK/other.pub" "$WORK/defs41" --now "$NOW"
# Release rules do not apply to definitions.
expect_ok defs-verify-ignores-release verify defs41 --installed 999 --minimum-svn 99 --now "$NOW"

cp -r "$WORK/defs41" "$WORK/defs-tampered"
printf 'x' | dd of="$WORK/defs-tampered/wraith.defs" bs=1 seek=300 conv=notrunc 2>/dev/null
expect_fail defs-verify-tampered "manifest: wraith.defs" verify defs-tampered --now "$NOW"

cp -r "$WORK/defs41" "$WORK/defs-swapped"
cp "$WORK/v40.defs" "$WORK/defs-swapped/wraith.defs"
expect_fail defs-verify-swapped-older "manifest: wraith.defs" verify defs-swapped --now "$NOW"

# Shipped inside a whole release too.
expect_ok defs-in-release pack withdefs --boot-manifest "$WORK/boot.manifest" \
    --definitions "$WORK/v41.defs"
expect_ok defs-in-release-verify verify withdefs --installed 95 --now "$NOW"
expect_fail defs-in-release-bad "definitions file does not match" pack withbad \
    --boot-manifest "$WORK/boot.manifest" --definitions "$WORK/text.defs"

# --- Signed key lists (docs/security/KEY_LIST.md) ---
"$TOOL" keygen "$WORK/root.key" "$WORK/root.pub"
"$TOOL" keygen "$WORK/rootx.key" "$WORK/rootx.pub"
"$TOOL" keygen "$WORK/rel-b.key" "$WORK/rel-b.pub"
# release.key (from above) is key A: may sign everything. Key B: updates only.
kl() { out=$1; shift; "$TOOL" key-list "$WORK/root.key" "$WORK/$out" --issued "$ISSUED" "$@"; }
expect_ok kl-good kl list1.kl --sequence 1 \
    --key "$WORK/release.pub" boot,update,definitions 365 --key "$WORK/rel-b.pub" update 365
expect_ok kl-withdraw-b kl list2.kl --sequence 2 --key "$WORK/release.pub" boot,update,definitions 365
expect_fail kl-existing "must not exist" kl list1.kl --sequence 3 --key "$WORK/release.pub" boot 10
expect_fail kl-no-sequence "required" kl noseq.kl --key "$WORK/release.pub" boot 10
expect_fail kl-no-key "at least one --key" kl nokey.kl --sequence 1
expect_fail kl-bad-uses "bad uses" kl baduse.kl --sequence 1 --key "$WORK/release.pub" kernel 10
expect_fail kl-twice-uses "bad uses" kl twice.kl --sequence 1 --key "$WORK/release.pub" boot,boot 10
expect_fail kl-root-listed "root key is listed" kl rootin.kl --sequence 1 --key "$WORK/root.pub" boot 10
expect_fail kl-duplicate "listed twice" kl dup.kl --sequence 1 \
    --key "$WORK/release.pub" boot 10 --key "$WORK/release.pub" update 10
[ ! -f "$WORK/rootin.kl" ] || bad "nothing written on a refused list"

vkl() { list=$1; shift; "$TOOL" verify-key-list "$WORK/root.pub" "$WORK/$list" "$@"; }
expect_ok vkl-good vkl list1.kl --now "$NOW"
grep -q "uses update from" "$WORK/out.txt" || bad "vkl-good prints key B's use"
expect_ok vkl-no-time vkl list1.kl --no-time
expect_ok vkl-same-sequence vkl list1.kl --now "$NOW" --minimum-sequence 1
expect_fail vkl-older "older than the newest" vkl list1.kl --now "$NOW" --minimum-sequence 2
expect_fail vkl-older-at-boot "older than the newest" vkl list1.kl --no-time --minimum-sequence 2
expect_fail vkl-expired "expired" vkl list1.kl --now $((ISSUED + 91 * 86400))
expect_fail vkl-other-root "not trusted" \
    "$TOOL" verify-key-list "$WORK/rootx.pub" "$WORK/list1.kl" --now "$NOW"
cp "$WORK/list1.kl" "$WORK/edited.kl"
printf '\377' | dd of="$WORK/edited.kl" bs=1 seek=70 conv=notrunc 2>/dev/null
expect_fail vkl-edited "signature" vkl edited.kl --now "$NOW"

# An update signed by key B, checked through the key lists.
"$TOOL" sign "$WORK/rel-b.key" "$WORK/boot-b.manifest" --svn 5 --release 100 \
    --image kernel '\EFI\STARSTRUCK\kernel.elf' "$WORK/kernel.elf"
"$TOOL" pack-update "$WORK/rel-b.key" "$WORK/by-b" --svn 5 --release 100 --from 90 \
    --issued "$ISSUED" --kernel "$WORK/kernel.elf" --boot-manifest "$WORK/boot-b.manifest" >/dev/null
viakl() { dir=$1; shift; "$TOOL" verify-update "$WORK/root.pub" "$WORK/$dir" --installed 95 --now "$NOW" "$@"; }
expect_ok kl-update-by-b viakl by-b --key-list "$WORK/list1.kl"
expect_fail kl-update-b-withdrawn "not trusted" viakl by-b --key-list "$WORK/list2.kl"
expect_fail kl-update-old-list "older than the newest" viakl by-b \
    --key-list "$WORK/list1.kl" --minimum-sequence 2
expect_ok kl-update-by-a viakl good --key-list "$WORK/list2.kl"
# Key B may not sign definitions; key A may.
"$TOOL" pack-definitions "$WORK/rel-b.key" "$WORK/defs-by-b" --issued "$ISSUED" \
    --definitions "$WORK/v41.defs" >/dev/null
expect_fail kl-defs-wrong-use "not trusted" viakl defs-by-b --key-list "$WORK/list1.kl"
expect_ok kl-defs-by-a viakl defs41 --key-list "$WORK/list1.kl"
# A key's own window ends even while the list is still fresh.
"$TOOL" key-list "$WORK/root.key" "$WORK/long.kl" --issued "$ISSUED" --sequence 3 --days 900 \
    --key "$WORK/rel-b.pub" update 10 >/dev/null
expect_ok kl-key-window-open "$TOOL" verify-update "$WORK/root.pub" \
    "$WORK/by-b" --installed 95 --now $((ISSUED + 9 * 86400)) --key-list "$WORK/long.kl"
expect_fail kl-key-window-over "not trusted" "$TOOL" verify-update "$WORK/root.pub" \
    "$WORK/by-b" --installed 95 --now $((ISSUED + 20 * 86400)) --key-list "$WORK/long.kl"

# --- Root rotation (docs/security/KEY_LIST.md#replacing-the-root-key) ---
"$TOOL" keygen "$WORK/root2.key" "$WORK/root2.pub"
"$TOOL" keygen "$WORK/root3.key" "$WORK/root3.pub"
rot() { "$TOOL" rotate-root "$@" --issued "$ISSUED"; }
vrot() { "$TOOL" verify-root-rotation "$@"; }
expect_ok rot-make rot "$WORK/root.key" "$WORK/root2.key" "$WORK/rot1.rr" --number 1
expect_ok rot-make-2 rot "$WORK/root2.key" "$WORK/root3.key" "$WORK/rot2.rr" --number 2
expect_fail rot-existing "must not exist" rot "$WORK/root.key" "$WORK/root2.key" "$WORK/rot1.rr" --number 1
expect_fail rot-no-number "required" rot "$WORK/root.key" "$WORK/root2.key" "$WORK/rot0.rr"
expect_fail rot-same-key "same as the old" rot "$WORK/root.key" "$WORK/root.key" "$WORK/same.rr" --number 1
[ ! -f "$WORK/same.rr" ] || bad "nothing written on a refused rotation"

expect_ok rot-verify vrot "$WORK/root.pub" "$WORK/rot1.rr" --write-new-public "$WORK/learned2.pub"
cmp -s "$WORK/learned2.pub" "$WORK/root2.pub" || bad "rot-verify writes the new root's public key"
expect_fail rot-replay "not newer" vrot "$WORK/root.pub" "$WORK/rot1.rr" --stored-number 1
expect_fail rot-skip-ahead "does not use" vrot "$WORK/root.pub" "$WORK/rot2.rr"
expect_ok rot-chain vrot "$WORK/learned2.pub" "$WORK/rot2.rr" --stored-number 1
expect_fail rot-back "does not use" vrot "$WORK/root3.pub" "$WORK/rot1.rr" --stored-number 2
cp "$WORK/rot1.rr" "$WORK/rot-edited.rr"
printf '\001' | dd of="$WORK/rot-edited.rr" bs=1 seek=40 conv=notrunc 2>/dev/null
expect_fail rot-edited "did not sign" vrot "$WORK/root.pub" "$WORK/rot-edited.rr"

# After rotating, key lists come from the new root.
"$TOOL" key-list "$WORK/root2.key" "$WORK/list-r2.kl" --issued "$ISSUED" --sequence 3 \
    --key "$WORK/release.pub" boot,update,definitions 365 >/dev/null
expect_ok rot-new-root-list "$TOOL" verify-key-list "$WORK/learned2.pub" "$WORK/list-r2.kl" --now "$NOW"
expect_fail rot-old-root-list "not trusted" \
    "$TOOL" verify-key-list "$WORK/learned2.pub" "$WORK/list1.kl" --now "$NOW"

if [ "$failures" -ne 0 ]; then
    printf 'update pack tests: %d failed\n' "$failures" >&2
    exit 1
fi
printf 'update pack tests passed\n'
