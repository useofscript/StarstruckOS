#ifndef STARSTRUCK_X86_64_SOUND_PAGE_H
#define STARSTRUCK_X86_64_SOUND_PAGE_H

#include <stdint.h>
#include "audio_source.h"
#include "renderer2d.h"

/*
 * Settings > Sound (docs/architecture/builtin-apps.md 2.6): every sound
 * device, which one is the default, and the driver behind the picked one,
 * with buttons to make it the default, turn it off or on, and restart its
 * driver. It talks to the sound backend only through audio_source.h, so it
 * works the same over the sample devices and a real driver later.
 *
 * Settings draws the page list; this file draws and handles the page's own
 * area. Coordinates are relative to that area's top-left corner.
 */

/* Rows of the device list. */
#define STARSTRUCK_SOUND_PAGE_LIST_Y 44
#define STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT 12
#define STARSTRUCK_SOUND_PAGE_ROW_STEP 15
#define STARSTRUCK_SOUND_PAGE_ROW_HEIGHT 14U
/* The driver box sits this far above the bottom, the buttons below it. */
#define STARSTRUCK_SOUND_PAGE_DETAILS_FROM_BOTTOM 60
#define STARSTRUCK_SOUND_PAGE_DETAILS_HEIGHT 30U
#define STARSTRUCK_SOUND_PAGE_BUTTONS_FROM_BOTTOM 24
#define STARSTRUCK_SOUND_PAGE_BUTTON_HEIGHT 20U
#define STARSTRUCK_SOUND_PAGE_BUTTON_GAP 6
/* The smallest area the page draws into. */
#define STARSTRUCK_SOUND_PAGE_MIN_WIDTH 240U
#define STARSTRUCK_SOUND_PAGE_MIN_HEIGHT 160U

enum starstruck_sound_page_button {
    STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT = 0,
    STARSTRUCK_SOUND_PAGE_TURN_OFF_ON,
    STARSTRUCK_SOUND_PAGE_RESTART,
    STARSTRUCK_SOUND_PAGE_BUTTONS
};

/* What the last button press did, shown under the title. */
enum starstruck_sound_page_result {
    STARSTRUCK_SOUND_PAGE_RESULT_NONE = 0,
    STARSTRUCK_SOUND_PAGE_RESULT_DONE,
    STARSTRUCK_SOUND_PAGE_RESULT_REFUSED
};

struct starstruck_sound_page {
    struct starstruck_audio_snapshot snapshot;
    struct starstruck_audio_driver_info driver;
    /* The picked device, by id, so it survives the list changing. */
    uint32_t selected_id;
    uint8_t have_snapshot;
    uint8_t have_driver;
    uint8_t result;
    uint8_t reserved;
};

void starstruck_sound_page_init(struct starstruck_sound_page *page);

/*
 * Read the devices and the picked device's driver again. Called when the
 * page is shown and after each change. If the picked device is gone, the
 * default output is picked.
 */
void starstruck_sound_page_refresh(struct starstruck_sound_page *page,
                                   const struct starstruck_audio_backend *backend);

void starstruck_sound_page_draw(struct starstruck_renderer2d *renderer,
                                int32_t x, int32_t y,
                                uint32_t width, uint32_t height,
                                const struct starstruck_sound_page *page);

/* A left click; returns 1 when the page must be redrawn. */
int starstruck_sound_page_click(struct starstruck_sound_page *page,
                                const struct starstruck_audio_backend *backend,
                                uint32_t width, uint32_t height,
                                int32_t x, int32_t y);

/* Where a device row or a button sits, for drawing, clicks and tests. */
int starstruck_sound_page_row_rect(const struct starstruck_sound_page *page,
                                   uint32_t width, uint32_t height,
                                   uint32_t direction, uint32_t index,
                                   int32_t *x, int32_t *y,
                                   uint32_t *row_width);
int starstruck_sound_page_button_rect(uint32_t width, uint32_t height,
                                      uint32_t button, int32_t *x, int32_t *y,
                                      uint32_t *button_width);

/* The device the page has picked, or 0. */
const struct starstruck_audio_device *starstruck_sound_page_selected(
    const struct starstruck_sound_page *page, uint32_t *direction);

#endif
