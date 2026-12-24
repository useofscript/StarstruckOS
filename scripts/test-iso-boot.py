#!/usr/bin/env python3
"""Check the StarstruckOS live disc image and boot it the two ways people will.

1. Checks the file itself: small enough for a DVD-R (and even a CD-R), has a
   UEFI El Torito boot entry (for discs) and a GPT with an EFI System
   Partition (for USB sticks written with dd or Rufus in DD mode).
2. Boots it under QEMU + OVMF as a DVD drive, then as a USB stick, with no
   other disks attached, and waits until the kernel reaches the idle desktop.
3. Checks that the image file did not change (both drives are read-only, so
   nothing can be saved to the disc or stick).
4. Prints the image size and how much RAM the live boot uses.
5. Pulls the boot medium out while the live desktop runs (ejects the disc,
   unplugs the USB stick) and checks the drivers tell the kernel (stage L4).
6. Checks the live-mode RAM wipe: one boot leaves known marker bytes in
   RAM and reads guest RAM to prove the check can see them; a second boot
   leaves the same markers, shuts down, and guest RAM must not hold them.
7. Checks that live mode writes to no disk (stage L3): boots from a stick
   that QEMU lets the guest write, with a writable test disk and a saved-work
   disk attached as virtio disks. The kernel asks to write the test disk on
   purpose, and the storage code must refuse; afterwards not one byte of the
   stick or either disk may have changed.

With --secure-boot (stage L5, docs/security/LIVE_DISC_SIGNING.md) only the
DVD and USB boots run, with Secure Boot on (OVMF secboot firmware and
variables that trust the signing certificate); each must show the loader's
"Secure Boot is on" and "boot signature verified" lines. --expect-file FILE
checks that FILE's bytes are on the image (manifest, certificate);
--forbid-file FILE checks that neither FILE's bytes nor their first 32 bytes
are (the private keys used for signing). No image may hold a PEM private key.

See docs/architecture/live-image.md.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

SECTOR = 512
CD_SECTOR = 2048
DVD_R_BYTES = 4_700_000_000
CD_R_BYTES = 700 * 1024 * 1024
ESP_GUID = bytes.fromhex("28732ac11ff8d211ba4b00a0c93ec93b")  # C12A7328-F81F-11D2-BA4B-00A0C93EC93B

MEMORY_RE = re.compile(
    r"STARSTRUCKOS: idle memory; usable pages: (\d+); free pages: (\d+); "
    r"in-use pages: (\d+); kernel-allocated pages: (\d+); heap bytes: (\d+); "
    r"kernel image bytes: (\d+); kernel stack bytes: (\d+); "
    r"frame metadata bytes: (\d+)"
)
TIMING_RE = re.compile(
    r"STARSTRUCKOS: idle timing; tsc at kernel entry: (\d+); tsc at idle: (\d+)"
)
REQUIRED_MARKERS = (
    "STARSTRUCK UEFI: application entered",
    "STARSTRUCK UEFI: configuration parsed successfully",
    "STARSTRUCK UEFI: boot menu displayed",
    "STARSTRUCK UEFI: boot menu lists 2 start entries",
    "STARSTRUCK UEFI: boot menu timeout; default entry selected",
    "STARSTRUCK UEFI: ExitBootServices succeeded",
    "STARSTRUCK UEFI: live mode requested by the boot entry",
    "STARSTRUCKOS: x86_64 entry reached",
    "STARSTRUCKOS: live mode on: started from the live disc entry",
    "STARSTRUCKOS: live mode: memory wipe ready",
    "STARSTRUCKOS: live mode: first-boot setup skipped; it runs after installing",
    "STARSTRUCKOS: desktop back buffer ready",
)
FAILURE_MARKERS = ("STARSTRUCKOS: PANIC", "halted after exception", "halting safely",
                   "kernel staging failed")
MEMORY_MIB = 2048
WALL_TIMEOUT_SECONDS = 240
WIPE_MEMORY_MIB = 512
# Same bytes as live_wipe_marker() in kernel/x86_64/kernel.c.
WIPE_MARKER = bytes(((i * 37 + 11) ^ 0xA5) & 0xFF for i in range(64))
WIPE_RE = re.compile(r"STARSTRUCKOS: live mode: memory wiped; bytes: (\d+); ranges: (\d+); tsc cycles: (\d+)")
LIVE_DISK_MARKERS = (
    "STARSTRUCKOS: live mode: every disk write refused",
    "user data disk left untouched in live mode",
    "STARSTRUCKOS: virtio-blk scratch write refused in live mode; nothing written",
    "STARSTRUCKOS: live mode: files and settings kept in the RAM folder only",
)
# Lines that only appear when something was written to a disk.
LIVE_DISK_FORBIDDEN = (
    "written, flushed",
    "user data saved to",
    "user data disk recovered",
)
# Sector 0 signatures from kernel/x86_64/kernel.c and user_data_disk.h.
WRITABLE_SCRATCH_SIGNATURE = b"STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK"
USER_DATA_SIGNATURE = b"STARSTRUCK USER DATA DISK"
LIVE_DISK_BYTES = 8 * 1048576
# Stage L4: how each boot medium is pulled out (QEMU monitor command) and the
# kernel lines that show the driver found it and saw it go.
REMOVALS = {
    "dvd": ("eject -f disc",
            "STARSTRUCKOS: live mode: boot medium is the DVD drive on SATA port",
            "STARSTRUCKOS: live mode: boot medium removed: DVD drive on SATA port"),
    "usb": ("device_del stickdev",
            "STARSTRUCKOS: live mode: boot medium is the USB stick on port",
            "STARSTRUCKOS: live mode: boot medium removed: USB stick on port"),
}
REMOVAL_TIMEOUT_SECONDS = 60
READY_RE = re.compile(r"STARSTRUCKOS: live mode: memory wipe ready; reserved KiB: (\d+); reaches GiB: (\d+)")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def check_layout(iso):
    data = iso.read_bytes()
    size = len(data)
    problems = []
    if size > CD_R_BYTES:
        problems.append(f"image is {size} bytes; keep it under {CD_R_BYTES} so it fits a CD-R")
    if size % CD_SECTOR:
        problems.append("image size is not a whole number of 2048-byte disc sectors")

    # El Torito: a boot record volume descriptor, then a boot catalog whose
    # validation entry says "EFI" (platform 0xEF) for the UEFI boot image.
    record = data[17 * CD_SECTOR:18 * CD_SECTOR]
    if record[0:1] != b"\x00" or record[1:6] != b"CD001" or b"EL TORITO SPECIFICATION" not in record[7:39]:
        problems.append("no El Torito boot record (a DVD would not start)")
    else:
        catalog = struct.unpack_from("<I", record, 0x47)[0] * CD_SECTOR
        entries = data[catalog:catalog + CD_SECTOR]
        platforms = {entries[1]} | {entries[i + 1] for i in range(64, CD_SECTOR, 32)
                                    if entries[i] in (0x90, 0x91)}
        if 0xEF not in platforms:
            problems.append("El Torito catalog has no UEFI (0xEF) entry")

    # GPT for USB sticks: protective MBR, "EFI PART" header, an ESP entry.
    if data[510:512] != b"\x55\xaa":
        problems.append("no MBR boot signature (a USB stick would not start)")
    header = data[SECTOR:2 * SECTOR]
    esp_found = False
    if header[0:8] != b"EFI PART":
        problems.append("no GPT header (a USB stick would not start)")
    else:
        entries_lba, count, entry_size = struct.unpack_from("<QII", header, 72)
        for index in range(count):
            offset = entries_lba * SECTOR + index * entry_size
            entry = data[offset:offset + entry_size]
            if entry[0:16] == ESP_GUID:
                first, last = struct.unpack_from("<QQ", entry, 32)
                esp = data[first * SECTOR:(last + 1) * SECTOR]
                if esp[510:512] == b"\x55\xaa" and b"FAT" in esp[0x36:0x5A]:
                    esp_found = True
        if not esp_found:
            problems.append("GPT has no FAT EFI System Partition")
    return size, problems


def make_test_disk(path, signature):
    """A disk whose every byte is known: the signature, then a pattern, so
    any write (even of zeros) changes its hash."""
    pattern = bytes((i * 7 + 3) & 0xFF for i in range(SECTOR))
    data = bytearray(pattern * (LIVE_DISK_BYTES // SECTOR))
    data[:len(signature)] = signature
    path.write_bytes(bytes(data))


SECURE_BOOT = False
SECURE_BOOT_MARKERS = (
    "STARSTRUCK UEFI: Secure Boot is on",
    "STARSTRUCK UEFI: boot signature verified; security version: ",
)


def boot_command(kind, ovmf_code, vars_path, iso, debug_log, monitor, disks=()):
    command = ["qemu-system-x86_64", "-cpu", "max", "-m", str(MEMORY_MIB)]
    if SECURE_BOOT:
        command += [
            "-machine", "q35,smm=on",
            "-global", "driver=cfi.pflash01,property=secure,value=on",
            "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={ovmf_code}",
            "-drive", f"if=pflash,format=raw,unit=1,file={vars_path}",
        ]
    else:
        command += [
            "-machine", "q35",
            "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
            "-drive", f"if=pflash,format=raw,file={vars_path}",
        ]
    if kind == "dvd":
        command += [
            "-drive", f"if=none,id=disc,media=cdrom,format=raw,readonly=on,file={iso}",
            "-device", "ide-cd,drive=disc,bus=ide.0",
        ]
    elif kind == "usb":
        command += [
            "-device", "qemu-xhci,id=xhci",
            "-drive", f"if=none,id=stick,format=raw,readonly=on,file={iso}",
            "-device", "usb-storage,bus=xhci.0,drive=stick,id=stickdev",
        ]
    else:
        # "disks": the stick is writable here, so only the OS can keep it unchanged.
        command += [
            "-device", "qemu-xhci,id=xhci",
            "-drive", f"if=none,id=stick,format=raw,file={iso}",
            "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0",
        ]
    for index, disk in enumerate(disks):
        command += [
            "-drive", f"if=none,id=vblk{index},format=raw,file={disk}",
            "-device", f"virtio-blk-pci,drive=vblk{index},disable-legacy=on",
        ]
    command += [
        "-display", "none", "-serial", "none", "-monitor", f"unix:{monitor},server=on,wait=off",
        "-debugcon", f"file:{debug_log}", "-global", "isa-debugcon.iobase=0xe9",
        "-no-reboot", "-no-shutdown",
    ]
    return command


def boot(kind, ovmf_code, ovmf_vars, iso, log_dir, disks=()):
    debug_log = log_dir / f"live-{kind}.log"
    vars_path = log_dir / f"live-{kind}-vars.fd"
    monitor = log_dir / f"live-{kind}.sock"
    debug_log.unlink(missing_ok=True)
    monitor.unlink(missing_ok=True)
    shutil.copyfile(ovmf_vars, vars_path)
    command = boot_command(kind, ovmf_code, vars_path, iso, debug_log, monitor, disks)
    removal_seconds = None
    print(f"{kind}: " + " ".join(command), flush=True)

    started = time.monotonic()
    with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as process:
        try:
            while True:
                text = debug_log.read_text(errors="replace") if debug_log.exists() else ""
                if TIMING_RE.search(text):
                    break
                for marker in FAILURE_MARKERS:
                    if marker in text:
                        raise RuntimeError(f"{kind}: boot failed ({marker!r}). Debug log:\n{text}")
                if process.poll() is not None:
                    stderr = process.stderr.read().decode(errors="replace")
                    raise RuntimeError(f"{kind}: QEMU exited with status {process.returncode} "
                                       f"before the desktop went idle.\n{stderr}\nDebug log:\n{text}")
                if time.monotonic() - started > WALL_TIMEOUT_SECONDS:
                    raise RuntimeError(f"{kind}: no idle desktop within {WALL_TIMEOUT_SECONDS} s. "
                                       f"Debug log:\n{text}")
                time.sleep(0.2)
            if kind in REMOVALS:
                removal_seconds = pull_boot_medium(kind, monitor, debug_log, process)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    seconds = time.monotonic() - started
    vars_path.unlink(missing_ok=True)
    monitor.unlink(missing_ok=True)

    text = debug_log.read_text(errors="replace")
    required = REQUIRED_MARKERS + (SECURE_BOOT_MARKERS if SECURE_BOOT else ())
    missing = [marker for marker in required if marker not in text]
    if missing:
        raise RuntimeError(f"{kind}: missing boot markers {missing}. Debug log:\n{text}")
    if disks:
        missing = [marker for marker in LIVE_DISK_MARKERS if marker not in text]
        if missing:
            raise RuntimeError(f"{kind}: missing live disk markers {missing}. Debug log:\n{text}")
        found = [line for line in LIVE_DISK_FORBIDDEN if line in text]
        if found:
            raise RuntimeError(f"{kind}: live mode reported a disk write {found}. Debug log:\n{text}")
    memory = MEMORY_RE.search(text)
    if memory is None:
        raise RuntimeError(f"{kind}: idle memory line is missing or malformed")
    usable, free, in_use, allocated, heap, image, stack, metadata = (int(v) for v in memory.groups())
    kernel_bytes = image + stack + metadata + allocated * 4096
    result = {
        "kernel_ram_kib": -(-kernel_bytes // 1024),
        "unavailable_ram_kib": MEMORY_MIB * 1024 - free * 4,
        "host_seconds_to_idle_desktop": round(seconds, 1),
    }
    if removal_seconds is not None:
        result["removal_noticed_host_seconds"] = round(removal_seconds, 1)
    return result


def pull_boot_medium(kind, monitor, debug_log, process):
    """Stage L4: the driver must have claimed the boot medium; pull it out
    through the QEMU monitor and wait until the kernel logs the removal."""
    command, found, removed = REMOVALS[kind]
    text = debug_log.read_text(errors="replace")
    if found not in text:
        raise RuntimeError(f"{kind}: the driver did not recognise the boot medium ({found!r} "
                           f"missing). Debug log:\n{text}")
    if removed in text:
        raise RuntimeError(f"{kind}: removal reported before anything was removed. Debug log:\n{text}")
    print(f"{kind}: pulling the boot medium out: {command}", flush=True)
    monitor_command(monitor, command)
    pulled = time.monotonic()
    while time.monotonic() - pulled < REMOVAL_TIMEOUT_SECONDS:
        text = debug_log.read_text(errors="replace")
        if removed in text:
            return time.monotonic() - pulled
        for marker in FAILURE_MARKERS:
            if marker in text:
                raise RuntimeError(f"{kind}: failed after the boot medium was pulled ({marker!r}). "
                                   f"Debug log:\n{text}")
        if process.poll() is not None:
            raise RuntimeError(f"{kind}: QEMU exited after the boot medium was pulled. Debug log:\n{text}")
        time.sleep(0.2)
    raise RuntimeError(f"{kind}: no {removed!r} within {REMOVAL_TIMEOUT_SECONDS} s of pulling the "
                       f"boot medium. Debug log:\n{text}")


def monitor_command(path, command, timeout=120):
    """Runs one QEMU human-monitor command over its unix socket."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(path))
        data = b""
        while not data.endswith(b"(qemu) "):
            chunk = sock.recv(4096)
            if not chunk:
                break
            data += chunk
        sock.sendall(command.encode() + b"\n")
        data = b""
        while not data.endswith(b"(qemu) "):
            chunk = sock.recv(4096)
            if not chunk:
                break
            data += chunk
        return data.decode(errors="replace")


def wipe_boot(mode, ovmf_code, ovmf_vars, iso, log_dir):
    """mode 'plant': markers stay, RAM is read while running.
    mode 'wipe': markers are planted, then the live session shuts down."""
    debug_log = log_dir / f"wipe-{mode}.log"
    vars_path = log_dir / f"wipe-{mode}-vars.fd"
    monitor = log_dir / f"wipe-{mode}.sock"
    dump = log_dir / f"wipe-{mode}.ram"
    for path in (debug_log, monitor, dump):
        path.unlink(missing_ok=True)
    shutil.copyfile(ovmf_vars, vars_path)
    command = [
        "qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", str(WIPE_MEMORY_MIB),
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={vars_path}",
        "-drive", f"if=none,id=disc,media=cdrom,format=raw,readonly=on,file={iso}",
        "-device", "ide-cd,drive=disc,bus=ide.0",
        "-fw_cfg", f"name=opt/starstruck/live-wipe-test,string={mode}",
        "-display", "none", "-serial", "none",
        "-monitor", f"unix:{monitor},server=on,wait=off",
        "-debugcon", f"file:{debug_log}", "-global", "isa-debugcon.iobase=0xe9",
        "-no-reboot", "-no-shutdown",
    ]
    print(f"wipe-{mode}: " + " ".join(command), flush=True)
    wanted = ("STARSTRUCKOS: QEMU test run: live wipe markers planted" if mode == "plant"
              else "STARSTRUCKOS: live mode: memory wiped")
    started = time.monotonic()
    wipe_started = wipe_seconds = None
    with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as process:
        try:
            while True:
                text = debug_log.read_text(errors="replace") if debug_log.exists() else ""
                if wipe_started is None and "STARSTRUCKOS: live mode: wiping memory" in text:
                    wipe_started = time.monotonic()
                if wanted in text:
                    if wipe_started is not None:
                        wipe_seconds = time.monotonic() - wipe_started
                    break
                for marker in FAILURE_MARKERS:
                    if marker in text:
                        raise RuntimeError(f"wipe-{mode}: boot failed ({marker!r}). Debug log:\n{text}")
                if process.poll() is not None:
                    stderr = process.stderr.read().decode(errors="replace")
                    raise RuntimeError(f"wipe-{mode}: QEMU exited with status {process.returncode}."
                                       f"\n{stderr}\nDebug log:\n{text}")
                if time.monotonic() - started > WALL_TIMEOUT_SECONDS:
                    raise RuntimeError(f"wipe-{mode}: no {wanted!r} within {WALL_TIMEOUT_SECONDS} s. "
                                       f"Debug log:\n{text}")
                time.sleep(0.05)
            if mode == "wipe":
                # Wait until the guest has powered off (QEMU stops it, -no-shutdown).
                for _ in range(200):
                    status = monitor_command(monitor, "info status")
                    if "shutdown" in status or "paused" in status:
                        break
                    time.sleep(0.1)
                else:
                    raise RuntimeError(f"wipe-wipe: guest did not power off after the wipe: {status}")
            else:
                time.sleep(1.0)
            monitor_command(monitor, f'pmemsave 0 {WIPE_MEMORY_MIB * 1048576} "{dump}"')
            monitor_command(monitor, "quit", timeout=10)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    vars_path.unlink(missing_ok=True)
    text = debug_log.read_text(errors="replace")
    ram = dump.read_bytes()
    dump.unlink(missing_ok=True)
    if len(ram) != WIPE_MEMORY_MIB * 1048576:
        raise RuntimeError(f"wipe-{mode}: RAM dump has {len(ram)} bytes")
    copies = ram.count(WIPE_MARKER)
    result = {"marker_copies_in_ram": copies}
    ready = READY_RE.search(text)
    if ready is None:
        raise RuntimeError(f"wipe-{mode}: live memory wipe was not prepared. Debug log:\n{text}")
    result["wipe_reserved_kib"] = int(ready.group(1))
    if mode == "wipe":
        wiped = WIPE_RE.search(text)
        if wiped is None:
            raise RuntimeError(f"wipe-wipe: wipe summary missing. Debug log:\n{text}")
        result["wiped_bytes"] = int(wiped.group(1))
        result["wipe_host_seconds"] = round(wipe_seconds or 0.0, 2)
    return result


def check_no_disk_writes(ovmf_code, ovmf_vars, iso, log_dir):
    """Stage L3: a live boot with writable media attached changes no byte."""
    stick = log_dir / "live-stick.img"
    scratch = log_dir / "live-writable-scratch.img"
    user_data = log_dir / "live-user-data.img"
    shutil.copyfile(iso, stick)
    make_test_disk(scratch, WRITABLE_SCRATCH_SIGNATURE)
    make_test_disk(user_data, USER_DATA_SIGNATURE)
    paths = (stick, scratch, user_data)
    before = {path.name: sha256(path) for path in paths}
    result = boot("disks", ovmf_code, ovmf_vars, stick, log_dir, disks=(scratch, user_data))
    changed = [path.name for path in paths if sha256(path) != before[path.name]]
    for path in paths:
        path.unlink(missing_ok=True)
    if changed:
        raise RuntimeError(f"live mode changed {changed}; it must write to no disk")
    result["unchanged"] = sorted(before)
    return result


def check_wipe(ovmf_code, ovmf_vars, iso, log_dir):
    plant = wipe_boot("plant", ovmf_code, ovmf_vars, iso, log_dir)
    print(f"wipe check, markers left in RAM on purpose: {plant}", flush=True)
    if plant["marker_copies_in_ram"] < 2:
        raise RuntimeError("the RAM check could not find the planted markers, so it proves nothing")
    wipe = wipe_boot("wipe", ovmf_code, ovmf_vars, iso, log_dir)
    print(f"wipe check, after live shut down: {wipe}", flush=True)
    if wipe["marker_copies_in_ram"] != 0:
        raise RuntimeError(f"{wipe['marker_copies_in_ram']} marker copies survived the live wipe")
    if wipe["wiped_bytes"] < (WIPE_MEMORY_MIB * 1048576) * 3 // 4:
        raise RuntimeError(f"the wipe covered only {wipe['wiped_bytes']} bytes of {WIPE_MEMORY_MIB} MiB")
    return {"before": plant, "after": wipe}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--iso", required=True, type=Path)
    parser.add_argument("--ovmf-code", required=True)
    parser.add_argument("--ovmf-vars", required=True)
    parser.add_argument("--log-dir", required=True, type=Path)
    parser.add_argument("--secure-boot", action="store_true")
    parser.add_argument("--expect-file", action="append", default=[], type=Path)
    parser.add_argument("--forbid-file", action="append", default=[], type=Path)
    args = parser.parse_args()
    args.log_dir.mkdir(parents=True, exist_ok=True)
    global SECURE_BOOT
    SECURE_BOOT = args.secure_boot

    image = args.iso.read_bytes()
    if b"PRIVATE KEY-----" in image:
        print("the image holds a PEM private key")
        return 1
    for path in args.expect_file:
        if path.read_bytes() not in image:
            print(f"{path.name} is not on the image")
            return 1
    for path in args.forbid_file:
        secret = path.read_bytes()
        if not secret or secret in image or (len(secret) >= 32 and secret[:32] in image):
            print(f"{path.name} (a signing key) is on the image, or empty")
            return 1
    del image
    if args.expect_file or args.forbid_file:
        print(f"Image contents ok: {len(args.expect_file)} expected file(s) present, "
              f"{len(args.forbid_file)} signing key(s) absent.")

    size, problems = check_layout(args.iso)
    if problems:
        for problem in problems:
            print("ISO layout problem: " + problem)
        return 1
    print(f"ISO layout ok: {size} bytes, UEFI El Torito entry and GPT EFI System Partition present.")

    before = sha256(args.iso)
    results = {}
    try:
        for kind in ("dvd", "usb"):
            results[kind] = boot(kind, args.ovmf_code, args.ovmf_vars, args.iso, args.log_dir)
            print(f"{kind}: reached the idle desktop: {results[kind]}", flush=True)
    except RuntimeError as error:
        print(error)
        return 1
    if sha256(args.iso) != before:
        print("The ISO file changed during the boots; live mode must never write to its boot media.")
        return 1
    if SECURE_BOOT:
        lines = [f"- Secure Boot on, signed image ({size} bytes): started as a DVD and as a USB stick, "
                 "boot signature verified both times, image unchanged, signing keys not on it"]
        print("\n".join(lines))
        summary = os.environ.get("GITHUB_STEP_SUMMARY")
        if summary:
            with open(summary, "a", encoding="utf-8") as handle:
                handle.write("\n".join(lines) + "\n")
        return 0
    try:
        no_writes = check_no_disk_writes(args.ovmf_code, args.ovmf_vars, args.iso, args.log_dir)
    except RuntimeError as error:
        print(error)
        return 1
    print(f"live boot with writable disks: nothing changed: {no_writes}", flush=True)
    try:
        wipe = check_wipe(args.ovmf_code, args.ovmf_vars, args.iso, args.log_dir)
    except RuntimeError as error:
        print(error)
        return 1

    report = {
        "iso_bytes": size,
        "iso_mib": round(size / 1048576, 2),
        "fits_dvd_r": size <= DVD_R_BYTES,
        "fits_cd_r": size <= CD_R_BYTES,
        "sha256": before,
        "boots": results,
        "live_no_disk_writes": no_writes,
        "live_wipe": wipe,
    }
    (args.log_dir / "live-iso-report.json").write_text(json.dumps(report, indent=2) + "\n")
    lines = [
        "### StarstruckOS live disc image",
        "",
        f"- Image size: {size} bytes ({report['iso_mib']} MiB); fits a DVD-R: yes; fits a CD-R: yes",
        f"- SHA-256: `{before}`",
    ]
    for kind, label in (("dvd", "Started as a DVD"), ("usb", "Started as a USB stick")):
        r = results[kind]
        lines.append(f"- {label}: idle desktop reached; kernel RAM {r['kernel_ram_kib']} KiB; "
                     f"RAM not free for programs {r['unavailable_ram_kib']} KiB of {MEMORY_MIB} MiB")
        if "removal_noticed_host_seconds" in r:
            lines.append(f"  - Pulled out while running: the kernel was told after about "
                         f"{r['removal_noticed_host_seconds']} s of CI host time")
    lines.append(f"- Live mode with a writable stick, a writable test disk and a saved-work disk: "
                 f"every write refused, no byte changed; kernel RAM {no_writes['kernel_ram_kib']} KiB")
    after = wipe["after"]
    lines.append(f"- Live RAM wipe at shut down ({WIPE_MEMORY_MIB} MiB machine): {after['wiped_bytes']} bytes zeroed "
                 f"in about {after['wipe_host_seconds']} s of CI host time; marker copies before "
                 f"{wipe['before']['marker_copies_in_ram']}, after 0; reserved {after['wipe_reserved_kib']} KiB")
    print("\n".join(lines))
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as handle:
            handle.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
