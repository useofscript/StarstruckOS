#!/usr/bin/env python3
"""Boot StarstruckOS on the low-end reference machine and check its budgets.

The reference machine stands in for a Celeron-class PC: a 2-core Intel Atom
(Goldmont, "Denverton") CPU model with SSE4.2 and XSAVE but no AVX, and 2 GiB
of RAM. QEMU runs it with -icount so that guest time is counted in executed
instructions instead of host wall-clock time. That makes the numbers repeat
on any host, including GitHub's software-emulated runners.

The kernel prints two marker lines the first time it goes idle:

  STARSTRUCKOS: idle memory; usable pages: U; free pages: F; in-use pages: N; ...
  STARSTRUCKOS: idle timing; tsc at kernel entry: E; tsc at idle: I

Under -icount the TSC counts virtual nanoseconds since machine reset, so
I / 1e6 is the boot time in virtual milliseconds and (I - E) / 1e6 is the
part spent in the kernel.

See docs/architecture/performance-budget.md for what these numbers mean.
"""

import argparse
import json
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

MEMORY_RE = re.compile(
    r"STARSTRUCKOS: idle memory; usable pages: (\d+); free pages: (\d+); "
    r"in-use pages: (\d+); kernel-allocated pages: (\d+); heap bytes: (\d+); "
    r"kernel image bytes: (\d+); kernel stack bytes: (\d+); "
    r"frame metadata bytes: (\d+)"
)
TIMING_RE = re.compile(
    r"STARSTRUCKOS: idle timing; tsc at kernel entry: (\d+); tsc at idle: (\d+)"
)
FAILURE_MARKERS = ("STARSTRUCKOS: PANIC", "halted after exception", "halting safely")
# Printed at kernel entry when the CPU has no AVX. (The test kernel's AVX
# smoke prints its own "skipped; AVX unavailable" line as well.)
NO_AVX_MARKER = "STARSTRUCKOS: AVX unavailable; task state holds x87 and SSE only"
WALL_TIMEOUT_SECONDS = 180


def qemu_command(machine, ovmf_code, vars_path, esp, debug_log):
    return [
        "qemu-system-x86_64",
        "-machine", machine["qemu_machine"],
        "-cpu", machine["cpu"],
        "-smp", str(machine["smp"]),
        "-m", str(machine["memory_mib"]),
        "-icount", machine["icount"],
        # Pin the guest clock so firmware sees the same date on every run.
        "-rtc", "base=2026-01-01T00:00:00,clock=vm",
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={vars_path}",
        "-drive", f"format=raw,file={esp}",
        "-display", "none",
        "-serial", "none",
        "-monitor", "none",
        "-debugcon", f"file:{debug_log}",
        "-global", "isa-debugcon.iobase=0xe9",
        "-no-reboot",
        "-no-shutdown",
    ]


def boot_once(machine, ovmf_code, ovmf_vars, esp, log_dir, index):
    debug_log = log_dir / f"perf-budget-run{index}.log"
    vars_path = log_dir / f"perf-budget-vars{index}.fd"
    debug_log.unlink(missing_ok=True)
    shutil.copyfile(ovmf_vars, vars_path)
    command = qemu_command(machine, ovmf_code, vars_path, esp, debug_log)
    if index == 1:
        print("QEMU command: " + " ".join(command))

    started = time.monotonic()
    with subprocess.Popen(
        command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE
    ) as process:
        try:
            while True:
                text = debug_log.read_text(errors="replace") if debug_log.exists() else ""
                if TIMING_RE.search(text):
                    break
                for marker in FAILURE_MARKERS:
                    if marker in text:
                        raise RuntimeError(
                            f"run {index}: kernel reported a failure ({marker!r}). "
                            f"Debug log:\n{text}"
                        )
                if process.poll() is not None:
                    stderr = process.stderr.read().decode(errors="replace")
                    raise RuntimeError(
                        f"run {index}: QEMU exited with status {process.returncode} "
                        f"before the kernel went idle.\n{stderr}\nDebug log:\n{text}"
                    )
                if time.monotonic() - started > WALL_TIMEOUT_SECONDS:
                    raise RuntimeError(
                        f"run {index}: kernel did not go idle within "
                        f"{WALL_TIMEOUT_SECONDS} s of host time. Debug log:\n{text}"
                    )
                time.sleep(0.1)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    wall = time.monotonic() - started
    vars_path.unlink(missing_ok=True)

    text = debug_log.read_text(errors="replace")
    memory = MEMORY_RE.search(text)
    timing = TIMING_RE.search(text)
    if memory is None or timing is None:
        raise RuntimeError(f"run {index}: idle marker lines are missing or malformed")
    (usable, free, in_use, allocated, heap_bytes,
     image_bytes, stack_bytes, metadata_bytes) = (int(v) for v in memory.groups())
    if usable - free != in_use:
        raise RuntimeError(f"run {index}: idle memory line does not add up")
    entry_tsc, idle_tsc = (int(v) for v in timing.groups())
    if not 0 < entry_tsc < idle_tsc:
        raise RuntimeError(f"run {index}: TSC values are not increasing")
    kernel_bytes = image_bytes + stack_bytes + metadata_bytes + allocated * 4096
    return {
        # RAM the kernel itself holds once idle.
        "kernel_ram_kib": -(-kernel_bytes // 1024),
        # Installed RAM that is not free for programs once idle: the kernel's
        # share plus everything firmware and the loader still hold.
        "unavailable_ram_kib": machine["memory_mib"] * 1024 - free * 4,
        "image_kib": -(-image_bytes // 1024),
        "stack_kib": stack_bytes // 1024,
        "metadata_kib": metadata_bytes // 1024,
        "kernel_allocated_kib": allocated * 4,
        "heap_bytes": heap_bytes,
        "usable_mib": usable // 256,
        "firmware_and_loader_ms": entry_tsc / 1e6,
        "kernel_boot_ms": (idle_tsc - entry_tsc) / 1e6,
        "total_boot_ms": idle_tsc / 1e6,
        "no_avx_path": NO_AVX_MARKER in text,
        "xsave_mode": "XSAVE" if "XSAVE task-state management active" in text else "FXSAVE",
        "host_wall_s": wall,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ovmf-code", required=True)
    parser.add_argument("--ovmf-vars", required=True)
    parser.add_argument("--esp", required=True)
    parser.add_argument("--budget", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--runs", type=int, default=0,
                        help="override the number of boots in the budget file")
    args = parser.parse_args()

    config = json.loads(Path(args.budget).read_text())
    machine = config["machine"]
    budgets = config["budgets"]
    runs = args.runs or int(config["runs"])
    log_dir = Path(args.log_dir)
    log_dir.mkdir(parents=True, exist_ok=True)

    results = [
        boot_once(machine, args.ovmf_code, args.ovmf_vars, args.esp, log_dir, i)
        for i in range(1, runs + 1)
    ]

    print(f"Reference machine: {machine['name']} ({machine['cpu'].split(',')[0]}, "
          f"{machine['smp']} cores, {machine['memory_mib']} MiB, icount {machine['icount']})")
    print(f"Usable RAM seen by the kernel: {results[0]['usable_mib']} MiB; "
          f"extended state: {results[0]['xsave_mode']}; "
          f"AVX-free path taken: {'yes' if results[0]['no_avx_path'] else 'no'}")
    for i, result in enumerate(results, 1):
        print(f"  run {i}: kernel RAM {result['kernel_ram_kib']} KiB "
              f"(image {result['image_kib']}, stack {result['stack_kib']}, "
              f"frame metadata {result['metadata_kib']}, "
              f"allocated {result['kernel_allocated_kib']}; "
              f"heap {result['heap_bytes']} bytes in use); "
              f"not free {result['unavailable_ram_kib']} KiB; "
              f"boot {result['total_boot_ms']:.1f} ms "
              f"(firmware+loader {result['firmware_and_loader_ms']:.1f}, "
              f"kernel {result['kernel_boot_ms']:.1f}); "
              f"host time {result['host_wall_s']:.1f} s")

    failed = False
    # -icount makes every boot execute the same instructions, so the runs must
    # agree. If they drift, the measurement itself is broken, not the kernel.
    for key, tolerance in (("kernel_ram_kib", 0.0), ("unavailable_ram_kib", 0.0),
                           ("kernel_boot_ms", 0.02), ("total_boot_ms", 0.02)):
        values = [r[key] for r in results]
        median = statistics.median(values)
        if any(abs(v - median) > tolerance * median for v in values):
            print(f"FAIL: {key} is not repeatable across runs: {values}")
            failed = True
    if not all(r["no_avx_path"] for r in results):
        print("FAIL: the kernel did not take its AVX-free path on a CPU without AVX")
        failed = True

    print(f"{'measure':<22}{'median':>14}{'budget':>14}  result")
    for key, unit in (("kernel_ram_kib", "KiB"), ("unavailable_ram_kib", "KiB"),
                      ("kernel_boot_ms", "ms"), ("total_boot_ms", "ms")):
        median = statistics.median(r[key] for r in results)
        budget = budgets[key]
        over = median > budget
        failed = failed or over
        print(f"{key:<22}{median:>10.1f} {unit:<3}{budget:>10} {unit:<3} "
              f"{'OVER BUDGET' if over else 'ok'}")

    if failed:
        print("Low-end performance budget check FAILED. If the increase is "
              "intended, raise the budget in scripts/perf-budget.json and say "
              "why in docs/architecture/performance-budget.md.")
        return 1
    print("Low-end performance budget check passed.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:  # report any harness failure as a test failure
        print(f"Low-end performance budget check failed: {error}", file=sys.stderr)
        raise SystemExit(1)
