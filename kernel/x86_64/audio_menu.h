#ifndef STARSTRUCK_X86_64_AUDIO_MENU_H
#define STARSTRUCK_X86_64_AUDIO_MENU_H

#include <stdint.h>
#include "audio_source.h"
#include "renderer2d.h"

/*
 * The audio menu (docs/architecture/builtin-apps.md 2.6): the glass pop-up
 * that opens from the speaker button on the taskbar. Volume slider with a
 * mute button, output and input pickers, the virtual surround switch, and a
 * link to Settings > Sound.
 *
 * All state lives in `struct starstruck_audio_menu` (under 1 KiB): a copy of
 * the last sound snapshot plus a few flags. It reads the backend only when
 * opened, when refreshed, and after a change; it costs nothing while closed.
 * Coordinates passed in are relative to the menu's top-left corner.
 */

#define STARSTRUCK_AUDIO_MENU_WIDTH 300U
#define STARSTRUCK_AUDIO_MENU_HEIGHT 264U

/* Parts of the menu, relative to its top-left corner. */
#define STARSTRUCK_AUDIO_MENU_MUTE_X 16
#define STARSTRUCK_AUDIO_MENU_MUTE_Y 40
#define STARSTRUCK_AUDIO_MENU_BUTTON 28U
#define STARSTRUCK_AUDIO_MENU_SLIDER_X 52
#define STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH 188U
#define STARSTRUCK_AUDIO_MENU_SLIDER_Y 40
#define STARSTRUCK_AUDIO_MENU_SLIDER_HEIGHT 28U
#define STARSTRUCK_AUDIO_MENU_OUTPUT_X 16
#define STARSTRUCK_AUDIO_MENU_OUTPUT_Y 96
#define STARSTRUCK_AUDIO_MENU_OUTPUT_WIDTH 268U
#define STARSTRUCK_AUDIO_MENU_MIC_X 16
#define STARSTRUCK_AUDIO_MENU_INPUT_X 48
#define STARSTRUCK_AUDIO_MENU_INPUT_Y 142
#define STARSTRUCK_AUDIO_MENU_INPUT_WIDTH 236U
#define STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT 26U
#define STARSTRUCK_AUDIO_MENU_LIST_STEP 22
#define STARSTRUCK_AUDIO_MENU_SURROUND_Y 184
#define STARSTRUCK_AUDIO_MENU_SWITCH_X 250
#define STARSTRUCK_AUDIO_MENU_SWITCH_WIDTH 34U
#define STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT 16U
#define STARSTRUCK_AUDIO_MENU_ADVANCED_X 16
#define STARSTRUCK_AUDIO_MENU_ADVANCED_Y 224
#define STARSTRUCK_AUDIO_MENU_ADVANCED_WIDTH 268U
#define STARSTRUCK_AUDIO_MENU_ADVANCED_HEIGHT 20U

/* What a press asks the desktop to do. */
#define STARSTRUCK_AUDIO_MENU_NOTHING 0
#define STARSTRUCK_AUDIO_MENU_REDRAW 1
/* Open Settings at the Sound page (and close the menu). */
#define STARSTRUCK_AUDIO_MENU_ADVANCED 2

/* Which device list is dropped down: none, or 1 + the direction. */
#define STARSTRUCK_AUDIO_MENU_LIST_NONE 0U

struct starstruck_audio_menu {
    struct starstruck_audio_snapshot snapshot;
    uint8_t list;
    /* The volume slider is held down. */
    uint8_t dragging;
    /* The last change was refused; the menu says so until the next one. */
    uint8_t refused;
    uint8_t reserved;
};

void starstruck_audio_menu_init(struct starstruck_audio_menu *menu);

/* Called when the menu opens: closes any list and reads the sound state. */
void starstruck_audio_menu_open(struct starstruck_audio_menu *menu,
                                const struct starstruck_audio_backend *backend);

/* Read the sound state again; returns 1 when something on screen changed. */
int starstruck_audio_menu_refresh(struct starstruck_audio_menu *menu,
                                  const struct starstruck_audio_backend *backend);

/* The mouse button went down at (x, y). Returns STARSTRUCK_AUDIO_MENU_*. */
int starstruck_audio_menu_press(struct starstruck_audio_menu *menu,
                                const struct starstruck_audio_backend *backend,
                                int32_t x, int32_t y);

/* The pointer moved with the button held; moves the slider if it is held. */
int starstruck_audio_menu_drag(struct starstruck_audio_menu *menu,
                               const struct starstruck_audio_backend *backend,
                               int32_t x, int32_t y);

/* The mouse button came up. */
void starstruck_audio_menu_release(struct starstruck_audio_menu *menu);

/* Draw the menu with its top-left corner at (x, y). */
void starstruck_audio_menu_draw(struct starstruck_renderer2d *renderer,
                                int32_t x, int32_t y,
                                const struct starstruck_audio_menu *menu);

/* How many sound waves the speaker shows: 0 to 3. */
uint32_t starstruck_audio_speaker_level(uint32_t volume, uint32_t muted);

/*
 * The speaker picture (20 x 16 pixels): a speaker with one to three waves
 * for the volume, or a red cross when muted. Used on the taskbar too.
 */
void starstruck_audio_draw_speaker(struct starstruck_renderer2d *renderer,
                                   int32_t x, int32_t y, uint32_t rgb,
                                   uint32_t volume, uint32_t muted);

/*
 * The speaker button at the right end of the taskbar (size x size pixels at
 * x, y): a thin divider to its left, a soft plate while the pointer rests on
 * it or its menu is open, and the speaker picture in white.
 */
void starstruck_audio_draw_tray_button(struct starstruck_renderer2d *renderer,
                                       int32_t x, int32_t y, uint32_t size,
                                       uint32_t hover, uint32_t open,
                                       uint32_t volume, uint32_t muted);

#endif
