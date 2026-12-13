#include "task_context.h"

#include <stddef.h>

_Static_assert(offsetof(struct starstruck_x64_task_context, rsp) == 0U, "context RSP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rip) == 8U, "context RIP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rbx) == 16U, "context RBX offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rbp) == 24U, "context RBP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r12) == 32U, "context R12 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r13) == 40U, "context R13 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r14) == 48U, "context R14 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r15) == 56U, "context R15 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, stack_base) == 64U, "context stack base offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, stack_size) == 72U, "context stack size offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, flags) == 80U, "context flags offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, xstate_area) == 128U, "XSAVE area offset changed");
_Static_assert(sizeof(struct starstruck_x64_task_context) == 4224U, "context size changed");
_Static_assert(_Alignof(struct starstruck_x64_task_context) >= 64U, "context alignment is insufficient");

extern void starstruck_x64_task_context_switch_asm(
    struct starstruck_x64_task_context *current,
    const struct starstruck_x64_task_context *next);

extern void starstruck_x64_task_start(void);

static int stack_range_valid(uint64_t base, uint64_t size)
{
    return base >= STARSTRUCK_X64_TASK_CONTEXT_STACK_MINIMUM &&
        (base & 0xFFFULL) == 0U &&
        size >= STARSTRUCK_X64_TASK_CONTEXT_STACK_MINIMUM &&
        (size & 0xFFFULL) == 0U &&
        base < STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT &&
        size <= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT - base;
}

static int xstate_configuration_valid(void)
{
    if (starstruck_x64_xstate_mode == STARSTRUCK_X64_XSTATE_FXSAVE)
        return starstruck_x64_xstate_area_size ==
            STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
    if (starstruck_x64_xstate_mode == STARSTRUCK_X64_XSTATE_XSAVE)
        return (starstruck_x64_xstate_mask == STARSTRUCK_X64_XCR0_LEGACY ||
                starstruck_x64_xstate_mask ==
                    (STARSTRUCK_X64_XCR0_LEGACY | STARSTRUCK_X64_XCR0_AVX)) &&
            starstruck_x64_xstate_area_size >= STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE &&
            starstruck_x64_xstate_area_size <= STARSTRUCK_X64_TASK_XSTATE_AREA_SIZE;
    return 0;
}

static void initialize_xstate_area(uint8_t *area)
{
    uint16_t *control_word = (uint16_t *)(void *)area;
    uint32_t *mxcsr = (uint32_t *)(void *)(area + 24U);

    /* XRSTOR initializes absent components; FXSAVE needs explicit defaults. */
    if (starstruck_x64_xstate_mode == STARSTRUCK_X64_XSTATE_FXSAVE) {
        control_word[0] = 0x037FU;
        mxcsr[0] = 0x00001F80U;
        mxcsr[1] = 0x0000FFBFU;
    }
}

int starstruck_x64_task_context_prepare_current(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size)
{
    uint64_t *words;
    size_t i;

    if (context == NULL || !xstate_configuration_valid() ||
        ((uintptr_t)context & 0x3FULL) != 0U ||
        !stack_range_valid(stack_base, stack_size))
        return 0;
    words = (uint64_t *)(void *)context;
    for (i = 0U; i < sizeof(*context) / sizeof(*words); ++i)
        words[i] = 0U;
    context->stack_base = stack_base;
    context->stack_size = stack_size;
    initialize_xstate_area(context->xstate_area);
    context->flags = STARSTRUCK_X64_TASK_CONTEXT_PREPARED;
    return 1;
}

int starstruck_x64_task_context_initialize(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit)
{
    uint64_t stack_end;
    uint64_t initial_rsp;
    uint64_t entry_address = (uint64_t)(uintptr_t)entry;
    uint64_t exit_address = (uint64_t)(uintptr_t)on_exit;

    if (context == NULL || entry == NULL || on_exit == NULL ||
        !stack_range_valid(stack_base, stack_size) ||
        entry_address < 0x1000ULL ||
        entry_address >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
        exit_address < 0x1000ULL ||
        exit_address >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT)
        return 0;

    stack_end = stack_base + stack_size;
    if ((stack_end & 0xFULL) != 0U || stack_end < stack_base + 8U)
        return 0;
    initial_rsp = stack_end - 8U;

    if (!starstruck_x64_task_context_prepare_current(
            context, stack_base, stack_size))
        return 0;

    context->rsp = initial_rsp;
    context->rip = (uint64_t)(uintptr_t)starstruck_x64_task_start;
    context->r12 = entry_address;
    context->r13 = (uint64_t)(uintptr_t)argument;
    context->r14 = exit_address;
    context->flags = STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
        STARSTRUCK_X64_TASK_CONTEXT_INITIAL;

    *(uint64_t *)(uintptr_t)initial_rsp = 0U;
    return starstruck_x64_task_context_valid(context);
}

int starstruck_x64_task_context_valid(
    const struct starstruck_x64_task_context *context)
{
    uint64_t stack_end;
    uint64_t expected_flags;

    if (context == NULL || !xstate_configuration_valid() ||
        ((uintptr_t)context & 0x3FULL) != 0U ||
        ((uintptr_t)context->xstate_area & 0x3FULL) != 0U ||
        !stack_range_valid(context->stack_base, context->stack_size) ||
        context->stack_size > UINT64_MAX - context->stack_base ||
        context->rip < 0x1000ULL ||
        context->rip >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
        context->rsp < context->stack_base)
        return 0;

    stack_end = context->stack_base + context->stack_size;
    if (context->rsp >= stack_end)
        return 0;

    expected_flags = context->flags;
    if (expected_flags == (STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
                           STARSTRUCK_X64_TASK_CONTEXT_INITIAL))
        return (context->rsp & 0xFULL) == 8U;
    if (expected_flags == (STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
                           STARSTRUCK_X64_TASK_CONTEXT_SAVED))
        return (context->rsp & 0xFULL) == 0U;
    return 0;
}

int starstruck_x64_task_context_switch(
    struct starstruck_x64_task_context *current,
    struct starstruck_x64_task_context *next)
{
    uint64_t current_rsp;

    if (current == NULL || next == NULL || current == next ||
        (current->flags != STARSTRUCK_X64_TASK_CONTEXT_PREPARED &&
         current->flags != (STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
                            STARSTRUCK_X64_TASK_CONTEXT_INITIAL) &&
         current->flags != (STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
                            STARSTRUCK_X64_TASK_CONTEXT_SAVED)) ||
        ((uintptr_t)current & 0x3FULL) != 0U ||
        !stack_range_valid(current->stack_base, current->stack_size) ||
        current->stack_size > UINT64_MAX - current->stack_base ||
        !starstruck_x64_task_context_valid(next))
        return 0;

    __asm__ __volatile__("movq %%rsp, %0" : "=r"(current_rsp));
    if (current_rsp < current->stack_base ||
        current_rsp >= current->stack_base + current->stack_size)
        return 0;

    starstruck_x64_task_context_switch_asm(current, next);
    return 1;
}
