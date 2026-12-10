#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "interrupts.h"

int main(void)
{
    uint16_t divisor = 0U;

    assert(starstruck_pit_compute_divisor(100U, &divisor));
    assert(divisor == 11932U);
    assert(starstruck_pit_compute_divisor(1000U, &divisor));
    assert(divisor == 1193U);
    assert(starstruck_pit_compute_divisor(STARSTRUCK_PIT_MIN_HZ, &divisor));
    assert(divisor <= 65535U && divisor > 0U);
    assert(starstruck_pit_compute_divisor(STARSTRUCK_PIT_MAX_HZ, &divisor));
    assert(divisor == 1U);
    assert(!starstruck_pit_compute_divisor(0U, &divisor));
    assert(!starstruck_pit_compute_divisor(STARSTRUCK_PIT_MIN_HZ - 1U, &divisor));
    assert(!starstruck_pit_compute_divisor(STARSTRUCK_PIT_MAX_HZ + 1U, &divisor));
    assert(!starstruck_pit_compute_divisor(100U, 0));

    puts("x86-64 PIT divisor tests passed");
    return 0;
}
