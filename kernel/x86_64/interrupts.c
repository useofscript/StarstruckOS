#include "interrupts.h"

int starstruck_pit_compute_divisor(uint32_t frequency_hz, uint16_t *divisor_out)
{
    uint64_t divisor;

    if (divisor_out == 0 || frequency_hz < STARSTRUCK_PIT_MIN_HZ ||
        frequency_hz > STARSTRUCK_PIT_MAX_HZ)
        return 0;

    divisor = ((uint64_t)STARSTRUCK_PIT_INPUT_HZ +
               ((uint64_t)frequency_hz / 2U)) / frequency_hz;
    if (divisor == 0U || divisor > 65535U)
        return 0;

    *divisor_out = (uint16_t)divisor;
    return 1;
}
