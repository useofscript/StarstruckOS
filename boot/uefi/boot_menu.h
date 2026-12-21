#ifndef STARSTRUCK_UEFI_BOOT_MENU_H
#define STARSTRUCK_UEFI_BOOT_MENU_H

#include <stddef.h>
#include <stdint.h>
#include "config.h"

/*
 * The boot menu's items and drawing, kept free of firmware calls so the
 * host tests can check them (boot/uefi/boot_menu_test.c). main.c asks the
 * firmware to put the drawn pixels on screen.
 *
 * Items are the start entries from starstruck.conf in file order, then
 * Restart and Shut down. Without a valid configuration there is one start
 * item, "Start StarstruckOS", which keeps the loader's safe defaults.
 */

#define STARSTRUCK_BOOT_MENU_MAX_ITEMS (STARSTRUCK_CONFIG_MAX_ENTRIES + 2U)

enum starstruck_boot_menu_action {
    STARSTRUCK_BOOT_MENU_START = 0,
    STARSTRUCK_BOOT_MENU_RESTART = 1,
    STARSTRUCK_BOOT_MENU_SHUT_DOWN = 2
};

struct starstruck_boot_menu_item {
    const char *label;
    enum starstruck_boot_menu_action action;
    /* Index into config->entries for START items with a configuration. */
    unsigned int entry;
};

struct starstruck_boot_menu {
    struct starstruck_boot_menu_item items[STARSTRUCK_BOOT_MENU_MAX_ITEMS];
    size_t count;
    /* Item chosen when the countdown runs out or Esc is pressed. */
    size_t default_item;
};

/* Builds the item list. config may be NULL (no valid configuration). */
int starstruck_boot_menu_build(
    const struct starstruck_boot_config *config,
    struct starstruck_boot_menu *menu);

/* Colours, as 0x00RRGGBB (the UEFI Blt pixel layout). */
#define STARSTRUCK_BOOT_MENU_BACKGROUND 0x0B1226U
#define STARSTRUCK_BOOT_MENU_TEXT 0xEEF2FAU
#define STARSTRUCK_BOOT_MENU_DIM_TEXT 0x9AA6BFU
#define STARSTRUCK_BOOT_MENU_HIGHLIGHT 0x2F6FE4U
#define STARSTRUCK_BOOT_MENU_WARNING 0xFFC857U

/*
 * Text size for a screen: each step is the 20 px desktop heading font made
 * that many times larger. About 1 for 600-799 rows, 2 for 800-1199, 3 above.
 */
uint32_t starstruck_boot_menu_zoom(uint32_t screen_width, uint32_t screen_height);

/* Height of one line of text at zoom. */
uint32_t starstruck_boot_menu_line_height(uint32_t zoom);

/* Width in pixels of text at zoom. Bytes outside printable ASCII draw as '?'. */
uint32_t starstruck_boot_menu_text_width(const char *text, uint32_t zoom);

/*
 * Fills a width x height strip with background, then draws text starting
 * x pixels from its left edge, vertically centred. Text that does not fit
 * is cut; nothing is written outside the strip. Returns 0 on bad arguments.
 */
int starstruck_boot_menu_draw_text(
    uint32_t *pixels, uint32_t width, uint32_t height,
    uint32_t x, const char *text, uint32_t zoom,
    uint32_t foreground, uint32_t background);

#endif
