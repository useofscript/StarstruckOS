# Low-end performance budget

Status: implemented Dec 14, 2026. QEMU only; not measured on physical hardware.

## Why

The project vision asks for minimal RAM and the best possible performance on the user's own hardware, including cheap machines. A goal like that drifts unless something checks it on every change. This note defines one low-end reference machine, the numbers measured on it, the budgets those numbers must stay under, and the CI check that enforces them.

## The reference machine

It stands in for a typical Celeron-class PC (for example a Gemini Lake Celeron N4000-class laptop or mini PC):

| Part | Setting | Why |
|---|---|---|
| CPU model | QEMU `Denverton-v2` (Intel Atom, Goldmont core), with the features QEMU's software CPU cannot provide removed: `-x2apic,-tsc-deadline,-spec-ctrl,-arch-capabilities,-ssbd` | Same core family as current low-end Celerons: SSE4.2 and XSAVE, **no AVX** |
| Cores | 2 (`-smp 2`) | Typical low-end core count; the kernel is single-CPU today, so the second core only costs firmware time |
| RAM | 2 GiB (`-m 2048`) | Common low-end configuration |
| Machine, firmware | `q35`, OVMF from Ubuntu 24.04 (`ovmf` 2024.02) | Same firmware as `make test-uefi` |
| Clock | `-icount shift=0,sleep=off` and `-rtc base=2026-01-01T00:00:00,clock=vm` | Makes time deterministic (see below) |
| Boot menu | `timeout=1` (shortest automatic boot) | The shipped config waits 3 s; that wait is a setting, not work |
| Disks | Only the boot ESP | Keeps every run identical; the virtio-blk tests stay in `make test-uefi` |

The machine definition and budgets live in `scripts/perf-budget.json`; `make test-perf-budget` and `scripts/perf-budget.py` read them from there.

### AVX and the existing UEFI test

`make test-uefi` uses `-cpu max` because it requires the user-mode AVX isolation smoke to pass. That test is left as is. The budget check is a separate QEMU run with the low-end CPU, and it also checks that the kernel takes its AVX-free path ("AVX unavailable; task state holds x87 and SSE only", printed at kernel entry) and still reaches idle.

Since Dec 24, 2026 the budget check measures `build/uefi-kernel.elf`, the kernel users get (also on the live disc). It is the same image as `build/uefi-test-kernel.elf` without the kernel-core boot self-tests (ring-3 programs, channels, spawn, faults, timer preemption, the WRAITH launch check), built with `-DSTARSTRUCK_BOOT_SELF_TESTS=0`. `make test-uefi` still boots the test kernel and checks every self-test marker. Leaving the self-tests out took about 26 KiB off the kernel image. On this CPU the kernel uses XSAVE with x87 and SSE state only. A one-off manual run with `Nehalem-v2` (no XSAVE, like pre-2011 Celerons) also reached idle using the FXSAVE fallback; that CPU is not part of CI.

## What is measured

The kernel prints two lines the first time its bootstrap loop has nothing to do and halts (the desktop has drawn and is waiting for input):

```
STARSTRUCKOS: idle memory; usable pages: …; free pages: …; in-use pages: …; kernel-allocated pages: …; heap bytes: …; kernel image bytes: …; kernel stack bytes: …; frame metadata bytes: …
STARSTRUCKOS: idle timing; tsc at kernel entry: …; tsc at idle: …
```

From them the script computes:

- **Kernel RAM**: kernel image (loaded segments including `.bss`) + kernel stack + PMM frame metadata + pages the kernel allocated from the PMM. This is the RAM the kernel itself is responsible for.
- **RAM not free for programs**: installed RAM (2 GiB) minus free PMM pages. This adds everything firmware and the UEFI loader still hold. Boot-services memory is reclaimed after the handoff (see `uefi-memory-map.md`), so what remains is loader memory the kernel still uses, runtime firmware memory, low memory below 1 MiB and firmware tables.
- **Kernel boot time**: TSC at idle minus TSC at kernel entry.
- **Total boot time**: TSC at idle, counted from machine reset. Includes OVMF, the UEFI loader and its 1 s menu wait.

### Why the time numbers repeat exactly

GitHub runners emulate the CPU in software (TCG), so wall-clock time there is slow and noisy. Under `-icount shift=0` QEMU advances guest time by exactly 1 ns per executed instruction, and `sleep=off` jumps guest time forward when the guest halts instead of waiting in real time. QEMU's TCG returns that guest time from `rdtsc`, so the TSC counts virtual nanoseconds since reset. The same kernel and firmware execute the same instructions on every run and every host, so the numbers come out identical (they did across every local run). The script boots 3 times, uses the median, and fails if runs disagree by more than 2% (time) or at all (memory), because that means the measurement itself broke.

### What the time numbers do not mean

They are **not** real Celeron timings. "1 instruction per nanosecond" is like a 1 GHz CPU that finishes one instruction per clock, with no caches, memory stalls or SIMD speed-ups modelled. A real Celeron may be faster or slower on any one step. What the numbers do show reliably is how much work boot takes and whether a change made it larger. Real hardware measurement is part of P6.

## Baseline (Dec 14, 2026; updated Dec 15 after the desktop back buffer and the 4-byte frame metadata records)

Toolchain: GCC 13.3.0, GNU ld 2.42, Rust 1.100.1, QEMU 8.2.2, OVMF 2024.02 (Ubuntu 24.04).

| Measure | Value | Budget | Headroom |
|---|---|---|---|
| Kernel RAM | 7,016 KiB (image 840, stack 64, frame metadata 2,048, allocated 4,064, of which 4,000 is the desktop back buffer) | 7,552 KiB | about 536 KiB, room for normal kernel growth before someone must look |
| RAM not free for programs | 14,160 KiB (52,764 before boot-services memory was reclaimed) | 16,384 KiB (16 MiB) | about 2.2 MiB, for firmware, loader or desktop changes |
| Kernel boot | 1,054 ms | 1,100 ms | about 4%; the desktop changes of Dec 14 and 15 (#242, #243) took it from about 886 ms, so the next desktop drawing work needs to win time back |
| Total boot | 3,218 ms (firmware and loader 2,164, of which 1,000 is the menu wait) | 3,500 ms | about 8% |

Memory budgets are tighter than time budgets because memory is counted exactly, while small instruction-count changes from unrelated code are normal.

### Where the time and memory go today

- **Kernel boot is almost all screen drawing.** Timestamps on the boot log show three full software redraws of roughly 280 ms each: the boot splash, the desktop drawn when the session starts, and the first redraw by the desktop task (timed on main at e1971de, where they made up about 855 of the 903 ms). Drawing once, drawing only what changed, and using SSE in the renderer are the obvious first wins (desktop/graphics work).
- **Frame metadata is the kernel's biggest table**: 4 bytes per physical page (two 16-bit counters, boot-info v5), about 2 MiB for 2 GiB. It scales with installed RAM (about 0.1%). It was 8 bytes per page until Dec 15, 2026.
- **Each task's saved CPU state area is 1 KiB, not 4 KiB** (x87, SSE and AVX need 832 bytes), which took about 96 KiB off the kernel image's static memory. The kernel RAM budget was lowered by the same amount (9,728 → 9,632 KiB).
- **Unused code and data are left out of the kernel image** at link time (`--gc-sections`, Dec 21, 2026). Code becomes part of the image, and costs RAM, only once the kernel actually calls it; this took about 196 KiB off.
- **UEFI boot-services memory is now reclaimed** after the handoff, which gave back about 40 MiB ("not free" went from 52,764 to 12,252 KiB) for about 96 KiB more frame metadata. Most of what is left is loader memory the kernel still runs on (page tables, stack, boot data) plus the loader's own dead buffers; reclaiming those needs the kernel to switch to its own page tables first.

## When the check fails

`make test-perf-budget` prints each run, then a table of median against budget, and exits non-zero if any measure is over budget, the runs disagree, or the kernel did not reach idle on the AVX-free CPU. The CI job then fails and the PR cannot merge.

What to do:

1. Find out what grew. The per-run line shows the breakdown; the full debug log of each run is in `build/perf-budget/`.
2. If the growth is a mistake, fix it.
3. If it is intended (a new feature that needs the memory or time), raise the budget in `scripts/perf-budget.json` **in the same PR**, and add a line to the change log below saying what grew, by how much and why.
4. When work makes a number clearly smaller, lower the budget too, so the gain is kept.

## Budget change log

| Date | Change | Reason |
|---|---|---|
| 2026-12-14 | Initial budgets | Baseline measured as above |
| 2026-12-14 | Kernel RAM 5,632 → 9,728 KiB | The desktop now draws each frame into a RAM back buffer and copies it to the screen in one go, so the screen no longer flickers and blending stops reading slow video memory. The buffer is one screen of pixels: 4,000 KiB at the reference machine's 1280x800 (measured kernel RAM went from about 5,168 to 9,168 KiB). The new budget keeps the same ~0.5 MiB headroom. Boot time is unchanged within noise (kernel 891 ms). See `desktop-glass.md` section 3.3. |
| 2026-12-14 | Kernel RAM 9,728 → 9,632 KiB | Each task's saved CPU state area shrank from 4 KiB to 1 KiB (x87, SSE and AVX need 832 bytes), which took 96 KiB off the kernel image. The budget drops by the same amount, keeping the same ~0.5 MiB headroom. |
| 2026-12-15 | Kernel RAM 9,632 → 7,592 KiB | Frame metadata records went from 8 to 4 bytes per page (boot-info v5), so the table went from 4,088 to 2,048 KiB. Measured kernel RAM 7,032 KiB and "not free" 14,176 KiB (on main as of #241). The kernel budget drops by the same 2,040 KiB. The "not free" budget stays at 16 MiB on purpose: the desktop back buffer had left it only ~170 KiB of room, and this gives about 2.2 MiB back for firmware, loader and desktop changes. |
| 2026-12-15 | Kernel RAM 7,592 → 7,568 KiB | Address-space mapping records went from 32 to 16 bytes, so each address space is 4,192 bytes instead of 8,288 and the six boot-smoke spaces in kernel `.bss` shrink by 24 KiB. Main had grown to 7,056 KiB (image 880) after #247; this brings it back to 7,032 KiB (image 856) and "not free" to 14,176 KiB. The kernel budget drops by the same 24 KiB. |
| 2026-12-15 | Kernel RAM 7,568 → 7,552 KiB | The boot self-tests now share two address-space objects instead of six (they run one after another and each is destroyed and zeroed before the next), so kernel `.bss` is 16 KiB smaller. Measured kernel RAM 7,016 KiB (image 840) and "not free" 14,160 KiB. The kernel budget drops by the same 16 KiB. |
| 2026-12-21 | Kernel RAM stays 7,552 KiB | The kernel is now linked with `--gc-sections` (and kernel C with `-ffunction-sections -fdata-sections`), so code and data that nothing uses are left out; most of it was Rust library code the kernel links but never calls. Measured kernel RAM went from 7,516 to 7,320 KiB (image 1,344 → 1,148 KiB) and "not free" from 14,680 to 14,484 KiB; boot time is unchanged (kernel 320 ms). The budget is kept on purpose rather than lowered: growth across channels since Dec 15 (image 840 → 1,344 KiB) had used almost all the ~0.5 MiB headroom, and keeping it gives back about 232 KiB, still under the usual headroom. |
