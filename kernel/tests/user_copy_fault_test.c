#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "user_copy_fault.h"

extern const uint8_t starstruck_x64_copy_fault_begin[];
extern const uint8_t starstruck_x64_copy_fault_end[];
extern const uint8_t starstruck_x64_copy_fault_fixup[];

static void test_user_copy_fault_recovery(void)
{
    struct starstruck_x64_interrupt_frame frame = {0};
    const uint64_t user_start = 0x4000ULL;

    assert(!starstruck_x64_user_copy_end());
    assert(!starstruck_x64_user_copy_begin(0U, 8U));
    assert(!starstruck_x64_user_copy_begin(user_start, 0U));
    assert(!starstruck_x64_user_copy_begin(0x00007FFFFFFFFFF0ULL, 32U));

    assert(starstruck_x64_user_copy_begin(user_start, 16U));
    assert(!starstruck_x64_user_copy_begin(user_start, 16U));

    frame.vector = 14U;
    frame.code_segment = 0x08U;
    frame.instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_begin;
    assert(starstruck_x64_user_copy_handle_page_fault(&frame, user_start + 4U));
    assert(frame.instruction_pointer ==
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_fixup);
    assert(starstruck_x64_user_copy_end());

    assert(starstruck_x64_user_copy_begin(user_start, 16U));
    frame.vector = 14U;
    frame.code_segment = 0x08U;
    frame.instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_begin;
    assert(!starstruck_x64_user_copy_handle_page_fault(&frame, user_start + 16U));
    assert(!starstruck_x64_user_copy_end());

    assert(starstruck_x64_user_copy_begin(user_start, 16U));
    frame.vector = 14U;
    frame.code_segment = 0x1BU;
    frame.instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_begin;
    assert(!starstruck_x64_user_copy_handle_page_fault(&frame, user_start + 1U));
    assert(!starstruck_x64_user_copy_end());

    assert(starstruck_x64_user_copy_begin(user_start, 16U));
    frame.vector = 14U;
    frame.code_segment = 0x08U;
    frame.instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_end;
    assert(!starstruck_x64_user_copy_handle_page_fault(&frame, user_start + 1U));
    assert(!starstruck_x64_user_copy_end());

    frame.vector = 13U;
    frame.code_segment = 0x08U;
    frame.instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_begin;
    assert(!starstruck_x64_user_copy_handle_page_fault(&frame, user_start + 1U));
}

static void test_assembly_copy_bytes(void)
{
    const uint8_t source[] = {0x10U, 0x20U, 0x30U, 0x40U, 0x50U};
    uint8_t destination[sizeof(source)] = {0U};

    assert(starstruck_x64_copy_bytes(destination, source, sizeof(source)));
    assert(memcmp(destination, source, sizeof(source)) == 0);
    assert(starstruck_x64_copy_bytes(NULL, NULL, 0U));
}

int main(void)
{
    test_user_copy_fault_recovery();
    test_assembly_copy_bytes();
    return 0;
}
