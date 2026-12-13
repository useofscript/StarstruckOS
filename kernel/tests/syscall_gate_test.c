#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "syscall_gate.h"

int main(void)
{
    struct starstruck_x64_idt_gate gate;
    struct starstruck_x64_idt_gate before;
    const uint64_t handler = 0x0000000000201234ULL;

    memset(&gate, 0xA5, sizeof(gate));
    assert(starstruck_x64_build_syscall_gate(&gate, handler, 0U));
    assert(gate.offset_low == 0x1234U);
    assert(gate.selector == STARSTRUCK_X64_KERNEL_CODE_SELECTOR);
    assert(gate.ist == 0U);
    assert(gate.type_attributes ==
           STARSTRUCK_X64_SYSCALL_GATE_DPL3_INTERRUPT);
    assert(gate.offset_middle == 0x20U);
    assert(gate.offset_high == 0U);
    assert(gate.reserved == 0U);

    assert(starstruck_x64_build_syscall_gate(
        &gate, 0xFFFF800000001234ULL, 7U));
    assert(gate.ist == 7U);
    assert(gate.offset_high == 0xFFFF8000U);

    before = gate;
    assert(!starstruck_x64_build_syscall_gate(&gate, 0U, 0U));
    assert(memcmp(&gate, &before, sizeof(gate)) == 0);
    assert(!starstruck_x64_build_syscall_gate(
        &gate, 0x0000800000000000ULL, 0U));
    assert(memcmp(&gate, &before, sizeof(gate)) == 0);
    assert(!starstruck_x64_build_syscall_gate(
        &gate, 0x0001000000000000ULL, 0U));
    assert(memcmp(&gate, &before, sizeof(gate)) == 0);
    assert(!starstruck_x64_build_syscall_gate(&gate, handler, 8U));
    assert(memcmp(&gate, &before, sizeof(gate)) == 0);
    assert(!starstruck_x64_build_syscall_gate(NULL, handler, 0U));

    return 0;
}
