#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "../x86_64/tss.h"

int main(void)
{
    struct starstruck_x64_tss tss;
    uint64_t low = 0U, high = 0U;
    const uint64_t stack_base = 0x00400000U;
    const uint64_t stack_size = 0x4000U;
    const uint64_t tss_base = 0x0000001200208000ULL;
    const uint32_t limit = 0xABCDEU;

    memset(&tss, 0, sizeof(tss));
    assert(sizeof(tss) == 104U);
    assert(starstruck_tss_configure_rsp0(&tss, stack_base, stack_size));
    assert(tss.rsp0 == stack_base + stack_size);
    assert((tss.rsp0 & 0xFULL) == 0U);
    assert(!starstruck_tss_configure_rsp0(&tss, stack_base + 1U, stack_size));
    assert(!starstruck_tss_configure_rsp0(&tss, stack_base, 2048U));
    assert(!starstruck_tss_configure_rsp0(&tss, UINT64_MAX - 0xFFFU, 0x2000U));
    assert(!starstruck_tss_configure_rsp0(&tss, 0x00007FFFFFFFF000ULL, 0x4000U));
    assert(!starstruck_tss_configure_rsp0(&tss, 0U, stack_size));
    assert(starstruck_tss_configure_ist1(&tss, stack_base, stack_size));
    assert(tss.ist1 == stack_base + stack_size);
    assert((tss.ist1 & 0xFU) == 0U);
    assert(tss.iomap_base == sizeof(tss));

    assert(!starstruck_tss_configure_ist1(&tss, stack_base + 1U, stack_size));
    assert(!starstruck_tss_configure_ist1(&tss, stack_base, 2048U));
    assert(!starstruck_tss_configure_ist1(&tss, UINT64_MAX - 0xFFFU, 0x2000U));
    assert(!starstruck_tss_configure_ist1(&tss, 0x00007FFFFFFFF000ULL, 0x4000U));
    assert(!starstruck_tss_configure_ist1(&tss, 0U, stack_size));

    assert(starstruck_tss_encode_descriptor(tss_base, limit, &low, &high));
    assert((low & 0xFFFFU) == (limit & 0xFFFFU));
    assert(((low >> 48) & 0x0FU) == ((limit >> 16) & 0x0FU));
    assert(((low >> 40) & 0xFFU) == 0x89U);
    assert(((low >> 16) & 0xFFFFFFU) == (tss_base & 0xFFFFFFU));
    assert(((low >> 56) & 0xFFU) == ((tss_base >> 24) & 0xFFU));
    assert(high == (tss_base >> 32));

    assert(!starstruck_tss_encode_descriptor(tss_base, 0x100000U, &low, &high));
    assert(!starstruck_tss_encode_descriptor(STARSTRUCK_X64_CANONICAL_LIMIT, limit, &low, &high));
    assert(!starstruck_tss_encode_descriptor(tss_base, limit, NULL, &high));

    return 0;
}
