# StarstruckOS architecture

## Bootstrap target

The first milestone is a BIOS-booted x86 system in QEMU. It is intentionally 32-bit so the boot sequence and processor state transitions remain easy to inspect.

## Boot chain

1. BIOS loads LBA 0 to physical address 0x7C00 and transfers control.
2. Stage 1 initializes real-mode segments and stack, saves the BIOS drive number, and uses INT 13h extensions (AH=42h) to load 16 sectors from LBA 1 to 0x8000.
3. Stage 2 loads 64 sectors from LBA 17 to 0x10000, enables A20, loads a flat GDT, and sets CR0.PE.
4. Stage 2 far-jumps into 32-bit protected mode, initializes data selectors and stack, then transfers control to the kernel entry.
5. The assembly entry calls the freestanding C kernel.

## Fixed disk layout

| LBA | Size | Purpose |
|---|---:|---|
| 0 | 512 B | Stage 1 |
| 1–16 | 8 KiB | Stage 2 |
| 17–80 | 32 KiB | Kernel image |

The current loader intentionally uses fixed sector counts. Do not exceed these limits until a loader extension adds image-size discovery and bounds checking.

## Memory map assumptions

- Stage 1: 0x7C00.
- Stage 2: 0x8000–0x9FFF.
- Kernel image: 0x10000–0x17FFF.
- Initial stack top: 0x90000.
- VGA text buffer: 0xB8000.

The bootstrap does not yet discover the machine's actual memory map. Later work must use BIOS E820 before leaving real mode, then pass a normalized memory map to the kernel.

## Near-term kernel design

The next kernel milestone should add serial output, IDT setup, exception handlers, and a panic path before enabling interrupts. Memory allocation and paging follow only after reliable diagnostics and CPU exception handling exist.

## Security boundary

The kernel is the privileged trusted computing base. Higher-level services, including Fyxa, must not execute inside ring 0. They should request privileged operations through narrow, typed, permission-checked system interfaces.
