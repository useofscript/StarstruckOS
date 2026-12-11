#include <stddef.h>
#include <stdint.h>

#include "tss.h"

_Static_assert(sizeof(struct starstruck_x64_tss) == 104U,
    "x86-64 TSS must use the 104-byte architectural layout");
_Static_assert(offsetof(struct starstruck_x64_tss, ist1) == 36U,
    "IST1 offset must match the x86-64 TSS layout");
_Static_assert(offsetof(struct starstruck_x64_tss, iomap_base) == 102U,
    "I/O bitmap offset must match the x86-64 TSS layout");

int starstruck_tss_configure_rsp0(
    struct starstruck_x64_tss *tss,
    uint64_t stack_base,
    uint64_t stack_size)
{
    uint64_t stack_top;

    if (tss == NULL || stack_base == 0U ||
        (stack_base & 0xFFFU) != 0U ||
        stack_size < STARSTRUCK_TSS_RSP0_STACK_MIN_SIZE ||
        (stack_size & 0xFULL) != 0U ||
        stack_size > UINT64_MAX - stack_base)
        return 0;

    stack_top = stack_base + stack_size;
    if (stack_top >= STARSTRUCK_X64_CANONICAL_LIMIT ||
        (stack_top & 0xFULL) != 0U)
        return 0;

    tss->rsp0 = stack_top;
    return 1;
}

int starstruck_tss_configure_ist1(
    struct starstruck_x64_tss *tss,
    uint64_t stack_base,
    uint64_t stack_size)
{
    uint64_t stack_top;

    if (tss == NULL || stack_base == 0U ||
        (stack_base & 0xFFFU) != 0U ||
        stack_size < STARSTRUCK_TSS_IST_STACK_MIN_SIZE ||
        (stack_size & 0xFULL) != 0U ||
        stack_size > UINT64_MAX - stack_base)
        return 0;

    stack_top = stack_base + stack_size;
    if (stack_top >= STARSTRUCK_X64_CANONICAL_LIMIT ||
        (stack_top & 0xFULL) != 0U)
        return 0;

    tss->ist1 = stack_top;
    /* No I/O bitmap is present; the bitmap offset is beyond the TSS limit. */
    tss->iomap_base = (uint16_t)sizeof(*tss);
    return 1;
}

int starstruck_tss_encode_descriptor(
    uint64_t tss_base,
    uint32_t tss_limit,
    uint64_t *descriptor_low,
    uint64_t *descriptor_high)
{
    uint64_t low;

    if (descriptor_low == NULL || descriptor_high == NULL ||
        tss_base >= STARSTRUCK_X64_CANONICAL_LIMIT ||
        tss_limit > 0xFFFFFU)
        return 0;

    low = ((uint64_t)tss_limit & 0xFFFFU) |
          ((tss_base & 0xFFFFFFU) << 16) |
          (0x89ULL << 40) |
          (((uint64_t)tss_limit & 0xF0000U) << 32) |
          (((tss_base >> 24) & 0xFFU) << 56);

    *descriptor_low = low;
    *descriptor_high = tss_base >> 32;
    return 1;
}
