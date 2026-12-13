#include "syscall_gate.h"

#include <stddef.h>

static int syscall_gate_handler_valid(uint64_t handler)
{
    uint64_t upper = handler >> 48U;
    uint64_t sign = (handler >> 47U) & 1U;

    if (handler == 0U)
        return 0;
    if (sign == 0U)
        return upper == 0U;
    return upper == 0xFFFFU;
}

int starstruck_x64_build_syscall_gate(
    struct starstruck_x64_idt_gate *gate,
    uint64_t handler,
    uint8_t ist_index)
{
    struct starstruck_x64_idt_gate candidate;

    if (gate == NULL || !syscall_gate_handler_valid(handler) ||
        ist_index > 7U)
        return 0;

    candidate.offset_low = (uint16_t)(handler & 0xFFFFU);
    candidate.selector = STARSTRUCK_X64_KERNEL_CODE_SELECTOR;
    candidate.ist = ist_index;
    candidate.type_attributes =
        STARSTRUCK_X64_SYSCALL_GATE_DPL3_INTERRUPT;
    candidate.offset_middle = (uint16_t)((handler >> 16U) & 0xFFFFU);
    candidate.offset_high = (uint32_t)(handler >> 32U);
    candidate.reserved = 0U;

    *gate = candidate;
    return 1;
}

_Static_assert(sizeof(struct starstruck_x64_idt_gate) == 16U,
               "x86-64 IDT gate must be 16 bytes");
