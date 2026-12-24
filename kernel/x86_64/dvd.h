#ifndef STARSTRUCK_X64_DVD_H
#define STARSTRUCK_X64_DVD_H

#include <stdint.h>

/*
 * DVD (and CD) drives on SATA, live mode only, implemented in Rust
 * (rust/kernel/src/drivers/ahci_dvd.rs; docs/architecture/live-image.md,
 * stage L4). The kernel maps the AHCI controller's registers (BAR5) and
 * lends one page; the driver looks for a packet (ATAPI) drive whose disc
 * holds the live image and reads nothing else. Hard disk ports are not
 * touched. While it runs, starstruck_rust_dvd_poll() asks the drive about
 * twice a second whether the disc is still there; an eject is reported
 * through boot_medium.h.
 */

struct starstruck_dvd_mmio {
    uint64_t registers;
    uint32_t register_bytes;
    uint32_t reserved;
    uint64_t page_virtual;
    uint64_t page_physical;
};

_Static_assert(sizeof(struct starstruck_dvd_mmio) == 32, "DVD mmio ABI");

struct starstruck_dvd_report {
    /* SATA ports the controller has. */
    uint32_t ports;
    /* Packet (DVD/CD) drives seen. */
    uint32_t drives;
    /* 1: the live disc was found; the drive keeps running with the page. */
    uint32_t running;
    /* Its SATA port. */
    uint32_t port;
};

_Static_assert(sizeof(struct starstruck_dvd_report) == 16, "DVD report ABI");

/* Live mode only. Returns 1 when the live disc was found (keep the page). */
uint32_t starstruck_rust_dvd_start(const struct starstruck_dvd_mmio *mmio,
                                   struct starstruck_dvd_report *report);

/* Idle loop, interrupts off. Returns 1 the one time the disc is seen gone. */
uint32_t starstruck_rust_dvd_poll(void);

#endif
