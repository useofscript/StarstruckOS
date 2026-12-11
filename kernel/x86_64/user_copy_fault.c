#include "user_copy_fault.h"

#define USER_COPY_MIN_ADDRESS 0x1000ULL
#define USER_COPY_ADDRESS_LIMIT 0x0000800000000000ULL

extern const uint8_t starstruck_x64_copy_fault_begin[];
extern const uint8_t starstruck_x64_copy_fault_end[];
extern const uint8_t starstruck_x64_copy_fault_fixup[];

struct starstruck_user_copy_context {
    volatile uint32_t active;
    volatile uint32_t faulted;
    uint64_t user_start;
    uint64_t user_end;
};

static struct starstruck_user_copy_context user_copy_context;

int starstruck_x64_user_copy_begin(uint64_t user_address, size_t length)
{
    if (length == 0U || user_address < USER_COPY_MIN_ADDRESS ||
        user_address >= USER_COPY_ADDRESS_LIMIT ||
        (uint64_t)length > USER_COPY_ADDRESS_LIMIT - user_address ||
        user_copy_context.active != 0U)
        return 0;

    user_copy_context.user_start = user_address;
    user_copy_context.user_end = user_address + (uint64_t)length;
    user_copy_context.faulted = 0U;
    __asm__ __volatile__("" : : : "memory");
    user_copy_context.active = 1U;
    return 1;
}

int starstruck_x64_user_copy_end(void)
{
    int faulted;

    __asm__ __volatile__("" : : : "memory");
    if (user_copy_context.active == 0U)
        return 0;
    faulted = user_copy_context.faulted != 0U;
    user_copy_context.active = 0U;
    user_copy_context.faulted = 0U;
    user_copy_context.user_start = 0U;
    user_copy_context.user_end = 0U;
    return faulted;
}

int starstruck_x64_user_copy_handle_page_fault(
    struct starstruck_x64_interrupt_frame *frame,
    uint64_t fault_address)
{
    uint64_t instruction_pointer;
    uint64_t copy_begin = (uint64_t)(uintptr_t)starstruck_x64_copy_fault_begin;
    uint64_t copy_end = (uint64_t)(uintptr_t)starstruck_x64_copy_fault_end;

    if (frame == NULL || frame->vector != 14U ||
        starstruck_x64_frame_from_user(frame) ||
        user_copy_context.active == 0U)
        return 0;

    instruction_pointer = frame->instruction_pointer;
    if (instruction_pointer < copy_begin || instruction_pointer >= copy_end ||
        fault_address < user_copy_context.user_start ||
        fault_address >= user_copy_context.user_end)
        return 0;

    user_copy_context.faulted = 1U;
    frame->instruction_pointer =
        (uint64_t)(uintptr_t)starstruck_x64_copy_fault_fixup;
    return 1;
}
