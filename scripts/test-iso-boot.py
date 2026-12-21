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

See docs/architecture/live-image.md.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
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
    "STARSTRUCKOS: desktop back buffer ready",
)
FAILURE_MARKERS = ("STARSTRUCKOS: PANIC", "halted after exception", "halting safely",
                   "kernel staging failed")
MEMORY_MIB = 2048
WALL_TIMEOUT_SECONDS = 240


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


def boot_command(kind, ovmf_code, vars_path, iso, debug_log):
    command = [
        "qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", str(MEMORY_MIB),
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={vars_path}",
    ]
    if kind == "dvd":
        command += [
            "-drive", f"if=none,id=disc,media=cdrom,format=raw,readonly=on,file={iso}",
            "-device", "ide-cd,drive=disc,bus=ide.0",
        ]
    else:
        command += [
            "-device", "qemu-xhci,id=xhci",
            "-drive", f"if=none,id=stick,format=raw,readonly=on,file={iso}",
            "-device", "usb-storage,bus=xhci.0,drive=stick",
        ]
    command += [
        "-display", "none", "-serial", "none", "-monitor", "none",
        "-debugcon", f"file:{debug_log}", "-global", "isa-debugcon.iobase=0xe9",
        "-no-reboot", "-no-shutdown",
    ]
    return command


def boot(kind, ovmf_code, ovmf_vars, iso, log_dir):
    debug_log = log_dir / f"live-{kind}.log"
    vars_path = log_dir / f"live-{kind}-vars.fd"
    debug_log.unlink(missing_ok=True)
    shutil.copyfile(ovmf_vars, vars_path)
    command = boot_command(kind, ovmf_code, vars_path, iso, debug_log)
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

    text = debug_log.read_text(errors="replace")
    missing = [marker for marker in REQUIRED_MARKERS if marker not in text]
    if missing:
        raise RuntimeError(f"{kind}: missing boot markers {missing}. Debug log:\n{text}")
    memory = MEMORY_RE.search(text)
    if memory is None:
        raise RuntimeError(f"{kind}: idle memory line is missing or malformed")
    usable, free, in_use, allocated, heap, image, stack, metadata = (int(v) for v in memory.groups())
    kernel_bytes = image + stack + metadata + allocated * 4096
    return {
        "kernel_ram_kib": -(-kernel_bytes // 1024),
        "unavailable_ram_kib": MEMORY_MIB * 1024 - free * 4,
        "host_seconds_to_idle_desktop": round(seconds, 1),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--iso", required=True, type=Path)
    parser.add_argument("--ovmf-code", required=True)
    parser.add_argument("--ovmf-vars", required=True)
    parser.add_argument("--log-dir", required=True, type=Path)
    args = parser.parse_args()
    args.log_dir.mkdir(parents=True, exist_ok=True)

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

    report = {
        "iso_bytes": size,
        "iso_mib": round(size / 1048576, 2),
        "fits_dvd_r": size <= DVD_R_BYTES,
        "fits_cd_r": size <= CD_R_BYTES,
        "sha256": before,
        "boots": results,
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
    print("\n".join(lines))
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as handle:
            handle.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
