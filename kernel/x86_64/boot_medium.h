#ifndef STARSTRUCK_X64_BOOT_MEDIUM_H
#define STARSTRUCK_X64_BOOT_MEDIUM_H

#include <stdint.h>

/*
 * Live mode support from the drivers (docs/architecture/live-image.md,
 * stage L4, Drivers half), implemented in Rust
 * (rust/kernel/src/drivers/boot_medium.rs).
 *
 * The USB stick and DVD drive drivers look for the live image on their
 * media. The one the live session started from becomes the boot medium;
 * when it is pulled out or ejected, starstruck_rust_boot_medium_removed()
 * starts returning 1. The drivers only report it: what happens next (RAM
 * wipe, power off) is the kernel's decision. Neither driver has a write
 * command; Storage's own live-mode gate (storage_live.h) refuses all
 * other disk writes.
 */

#define STARSTRUCK_BOOT_MEDIUM_NONE 0U
#define STARSTRUCK_BOOT_MEDIUM_USB_STICK 1U
#define STARSTRUCK_BOOT_MEDIUM_DVD 2U

struct starstruck_boot_medium {
    /* STARSTRUCK_BOOT_MEDIUM_*: NONE until a driver found the live image. */
    uint8_t kind;
    /* USB root port number, or SATA port number. */
    uint8_t location;
    /* 1 once that medium was removed; stays 1 for the rest of the boot. */
    uint8_t removed;
    uint8_t reserved;
};

_Static_assert(sizeof(struct starstruck_boot_medium) == 4, "boot medium ABI");

/* Called once by the kernel, before any driver starts. */
void starstruck_rust_drivers_set_live_mode(uint32_t on);

/*
 * Fills *status (may be NULL) and returns 1 once the boot medium was
 * removed. Cheap (no hardware access), safe to call from the idle loop.
 */
uint32_t starstruck_rust_boot_medium_removed(struct starstruck_boot_medium *status);

#endif
