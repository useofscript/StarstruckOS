#ifndef STARSTRUCK_X86_64_INTERRUPTS_H
#define STARSTRUCK_X86_64_INTERRUPTS_H

#include <stdint.h>

#define STARSTRUCK_PIT_INPUT_HZ 1193182U
#define STARSTRUCK_PIT_MIN_HZ 19U
#define STARSTRUCK_PIT_MAX_HZ STARSTRUCK_PIT_INPUT_HZ

/* Returns a rounded PIT channel-0 divisor in the architectural 1..65535 range. */
int starstruck_pit_compute_divisor(uint32_t frequency_hz, uint16_t *divisor_out);

#endif
