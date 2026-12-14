#ifndef STARSTRUCK_X86_64_INTERRUPTS_H
#define STARSTRUCK_X86_64_INTERRUPTS_H

#include <stdint.h>

#define STARSTRUCK_PIT_INPUT_HZ 1193182U
#define STARSTRUCK_PIT_MIN_HZ 19U
#define STARSTRUCK_PIT_MAX_HZ STARSTRUCK_PIT_INPUT_HZ

/*
 * Legacy 8259 PIC and 8253/8254 PIT setup, implemented in Rust
 * (rust/kernel/src/drivers/pic_pit.rs).
 */

/* Returns a rounded PIT channel-0 divisor in the architectural 1..65535 range. */
int starstruck_pit_compute_divisor(uint32_t frequency_hz, uint16_t *divisor_out);

/* Disables interrupts, remaps IRQ0-15 to vectors 0x20-0x2F and masks every line. */
void starstruck_pic_remap_and_mask(void);

/* Writes the PIC masks; a set bit masks that IRQ line. */
void starstruck_pic_set_masks(uint8_t master_mask, uint8_t slave_mask);

/* Acknowledges a PIC vector: the slave first for 0x28-0x2F, then the master. */
void starstruck_pic_end_of_interrupt(uint64_t vector);

/* Starts PIT channel 0 as a periodic timer; returns 0, writing nothing, if out of range. */
int starstruck_pit_start(uint32_t frequency_hz);

#endif
