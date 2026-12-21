#ifndef STARSTRUCK_UEFI_GOP_H
#define STARSTRUCK_UEFI_GOP_H

#include <efi.h>
#include "../include/boot_info.h"

/* Capture the active UEFI Graphics Output Protocol mode without changing it. */
int starstruck_gop_capture(
    EFI_BOOT_SERVICES *boot_services,
    struct starstruck_framebuffer_info *framebuffer);

/*
 * The boot menu draws through the firmware's Blt call, which takes 0x00RRGGBB
 * pixels whatever the screen's own pixel format is.
 */
struct starstruck_gop_screen {
    void *gop;
    uint32_t width;
    uint32_t height;
};

int starstruck_gop_screen_open(
    EFI_BOOT_SERVICES *boot_services,
    struct starstruck_gop_screen *screen);

/* Fills a rectangle with one colour. Returns 0 on failure. */
int starstruck_gop_screen_fill(
    const struct starstruck_gop_screen *screen,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t rgb);

/* Copies width x height pixels (tightly packed rows) to x, y. */
int starstruck_gop_screen_put(
    const struct starstruck_gop_screen *screen, uint32_t *pixels,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height);

#endif
