#ifndef STARSTRUCK_X64_SYSCALL_GATE_H
#define STARSTRUCK_X64_SYSCALL_GATE_H

#include <stdint.h>

/* Architectural 16-byte x86-64 IDT gate descriptor. */
struct starstruck_x64_idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

#define STARSTRUCK_X64_KERNEL_CODE_SELECTOR 0x08U
#define STARSTRUCK_X64_SYSCALL_GATE_DPL3_INTERRUPT 0xEEU

/*
 * Construct a present DPL3 interrupt gate targeting a canonical kernel
 * address. This helper does not install the gate into the live IDT.
 * On failure, the destination is left unchanged.
 */
int starstruck_x64_build_syscall_gate(
    struct starstruck_x64_idt_gate *gate,
    uint64_t handler,
    uint8_t ist_index);

#endif
