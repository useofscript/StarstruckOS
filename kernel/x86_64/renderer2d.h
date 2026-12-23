#ifndef STARSTRUCK_X86_64_RENDERER2D_H
#define STARSTRUCK_X86_64_RENDERER2D_H

#include <stddef.h>
#include <stddef.h>
#include <stdint.h>
#include "vfs.h"
#include "terminal_output.h"
#include "boot_info.h"
#include "desktop_layout.h"

/* Largest box-blur radius; bounds the per-line ring buffer on the stack. */
#define STARSTRUCK_RENDERER2D_MAX_BLUR_RADIUS 8U

struct starstruck_renderer2d {
    volatile uint32_t *pixels;
    const struct starstruck_framebuffer_info *info;
    uint64_t mapped_bytes;
    /*
     * Optional clip rectangle (damage tracking). While clip_active is set,
     * every drawing call writes only inside [clip_left, clip_right) x
     * [clip_top, clip_bottom), and glass effects read only inside it too.
     * Zero means no clip, so a zeroed renderer draws everywhere.
     */
    uint32_t clip_active;
    int32_t clip_left;
    int32_t clip_top;
    int32_t clip_right;
    int32_t clip_bottom;
    /*
     * The control the pointer rests on, one of STARSTRUCK_RENDERER2D_HOVER_*:
     * the start orb or a window caption button is drawn lit up. Zero means
     * none. Dock icons take their hover as a parameter instead.
     */
    uint32_t hover_control;
    /*
     * The app on each taskbar button (desktop_manager.h app ids), from
     * left to right, and how many buttons there are (5 to 8). Set with
     * starstruck_renderer2d_set_taskbar; init sets the five pinned apps.
     */
    uint8_t taskbar_apps[STARSTRUCK_DESKTOP_DOCK_SLOTS];
    uint32_t taskbar_count;
    /* Right-click menu row under the pointer (1-4), or 0. */
    uint32_t hover_context;
    /* The taskbar clock's two lines ("7:42 PM", "12/21/2026"); empty
     * until the kernel has read the PC's clock. */
    char clock_time[12];
    char clock_date[12];
};

/* App ids the taskbar can show: Files 1 to Notepad 8 (desktop_manager.h). */
#define STARSTRUCK_RENDERER2D_TASKBAR_APPS 8U

/*
 * Which app is on each taskbar button, as the window manager lists them.
 * A count outside 5..8, or an app id outside 1..8, leaves it unchanged
 * and returns 0.
 */
int starstruck_renderer2d_set_taskbar(struct starstruck_renderer2d *renderer,
    const uint8_t *apps, uint32_t count);

#define STARSTRUCK_RENDERER2D_HOVER_NONE 0U
#define STARSTRUCK_RENDERER2D_HOVER_START_ORB 1U
#define STARSTRUCK_RENDERER2D_HOVER_MINIMIZE 2U
#define STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE 3U
#define STARSTRUCK_RENDERER2D_HOVER_CLOSE 4U

int starstruck_renderer2d_init(
    struct starstruck_renderer2d *renderer,
    volatile void *pixels,
    uint64_t mapped_bytes,
    const struct starstruck_framebuffer_info *info);

void starstruck_renderer2d_pixel(
    struct starstruck_renderer2d *renderer, int32_t x, int32_t y, uint32_t rgb);
void starstruck_renderer2d_fill(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t rgb);
void starstruck_renderer2d_blend(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    uint32_t rgb, uint8_t alpha);
void starstruck_renderer2d_round_rect(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    uint32_t radius, uint32_t rgb, uint8_t alpha);
/* Frosted glass: blurs what is already drawn inside the rectangle, in place. */
void starstruck_renderer2d_frost(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t radius);
/*
 * Mirror the `rows` pixel rows that end just above `source_bottom` onto the
 * rows starting at `dest_top`, fading from `start_alpha` to clear. The
 * destination must not overlap the source (dest_top >= source_bottom).
 */
void starstruck_renderer2d_reflect(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t source_bottom, uint32_t width,
    int32_t dest_top, uint32_t rows, uint8_t start_alpha);
void starstruck_renderer2d_gradient(
    struct starstruck_renderer2d *renderer,
    uint32_t top_rgb, uint32_t bottom_rgb);
/*
 * Text in Arimo (Arial's letter widths; docs/architecture/desktop-fonts.md).
 * Scale 1 is the 12 px UI size, 2 the 20 px heading size. (x, y) is the
 * top-left of the capital letters; tails of g, p, y hang below. Text is
 * UTF-8; ASCII and Latin-1 (U+00A0-U+00FF) have glyphs, anything else
 * draws as '?'.
 */
void starstruck_renderer2d_text(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb, uint32_t scale);
/* The same, but a line wider than max_width ends in "..." instead. */
void starstruck_renderer2d_text_fit(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb, uint32_t scale,
    uint32_t max_width);
/* Width in pixels of the widest line of `text` at `scale`. */
uint32_t starstruck_renderer2d_text_width(const char *text, uint32_t scale);
/*
 * Fixed-width text (Cousine 12 px) for the terminal: every character is
 * STARSTRUCK_RENDERER2D_MONO_ADVANCE pixels wide.
 */
#define STARSTRUCK_RENDERER2D_MONO_ADVANCE 7U
void starstruck_renderer2d_text_mono(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb);
/*
 * Back buffer support (docs/architecture/desktop-glass.md 3.3): draw a frame
 * into a renderer backed by ordinary RAM, then copy the finished rows to the
 * screen in one pass. Both renderers must describe the same screen (size,
 * scanline length and pixel format). Rows past the bottom are ignored.
 * Returns 0 when the two do not match.
 */
/*
 * Limit drawing to one rectangle (clipped to the screen), or remove the
 * limit. Redrawing the whole scene with a clip set gives exactly the pixels
 * a full redraw would give inside the rectangle, as long as every blurred or
 * reflected area that touches the rectangle lies wholly inside it.
 */
void starstruck_renderer2d_set_clip(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height);
void starstruck_renderer2d_clear_clip(struct starstruck_renderer2d *renderer);
/* The taskbar clock's text; NULL or "" leaves that line empty. */
void starstruck_renderer2d_set_clock(struct starstruck_renderer2d *renderer,
    const char *time, const char *date);
/* Light up the start orb or a caption button on the next draws (or none). */
void starstruck_renderer2d_set_hover_control(
    struct starstruck_renderer2d *renderer, uint32_t control);

int starstruck_renderer2d_present_rows(
    struct starstruck_renderer2d *screen,
    const struct starstruck_renderer2d *back,
    uint32_t top, uint32_t rows);
void starstruck_renderer2d_boot_splash(struct starstruck_renderer2d *renderer);
/*
 * The name the start menu, lock screen and Settings > Accounts show for the
 * owner: set by first-boot setup (kernel/x86_64/setup_screen.c) or from the
 * name saved on the user data disk. Copied (at most 255 bytes, never cut
 * inside a UTF-8 character); NULL or "" means no name is known. There is no
 * preset account.
 */
void starstruck_renderer2d_set_account_name(const char *display_name);
/* A saved account: the display name, or the user name when that is empty. */
void starstruck_renderer2d_set_saved_account_name(const char *user_name,
                                                  const char *display_name);
/* The name set above, or "" when none is known. */
const char *starstruck_renderer2d_account_name(void);
/* What to show: the name set above, or "User" when none is known. */
const char *starstruck_renderer2d_account_label(void);
void starstruck_renderer2d_desktop_background(
    struct starstruck_renderer2d *renderer);
/*
 * The desktop with open apps marked on the taskbar. Bit N of running_mask
 * means the app in dock slot N is open (shown or minimized); focused_slot is
 * the slot whose window is on screen, or any value >= the slot count for
 * none. Open apps get a glass plate and a small bar under the icon; the
 * focused one is brighter and glows from below in its own colour.
 */
void starstruck_renderer2d_desktop_background_taskbar(
    struct starstruck_renderer2d *renderer,
    uint32_t running_mask, uint32_t focused_slot);
/*
 * The same, with the pointer resting on dock slot hover_slot (any value >=
 * the slot count for none): that icon gets a soft glass highlight, or a
 * brighter plate if the app is already open.
 */
void starstruck_renderer2d_desktop_taskbar_hover(
    struct starstruck_renderer2d *renderer,
    uint32_t running_mask, uint32_t focused_slot, uint32_t hover_slot);
void starstruck_renderer2d_app_window(
    struct starstruck_renderer2d *renderer,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height,
    uint32_t app_id,
    const char *explorer_path,
    const struct starstruck_vfs_entry *explorer_entries,
    size_t explorer_entry_count,
    size_t explorer_page,
    size_t explorer_selected_row,
    uint8_t explorer_editor_open,
    const char *explorer_editor_path,
    const char *explorer_editor_content,
    size_t explorer_editor_length,
    uint8_t explorer_editor_dirty,
    const char *explorer_status,
    const char *terminal_input,
    const struct starstruck_terminal_output *terminal_output,
    const char *terminal_status,
    const char *browser_address,
    const char *browser_title,
    const char *browser_content,
    size_t browser_content_length,
    uint8_t browser_address_focus);
/*
 * The desktop's right-click menu at the layout's rectangles; nothing when
 * it is closed. The row under the pointer (set_context_hover) is lit.
 */
void starstruck_renderer2d_context_menu(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout);
/* Row 1-4 of the right-click menu under the pointer, or 0 for none. */
void starstruck_renderer2d_set_context_hover(
    struct starstruck_renderer2d *renderer, uint32_t row);
/*
 * Aero Snap's see-through preview of where a dragged window will land if
 * it is let go now. Drawn under the dragged window.
 */
void starstruck_renderer2d_snap_preview(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height);
/*
 * The name of the app on taskbar button `slot`, in a small dark label just
 * above the button, as Windows shows while the pointer rests on it. Draw it
 * last so nothing covers it; a slot with no button draws nothing.
 */
void starstruck_renderer2d_taskbar_tooltip(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout, uint32_t slot);
/* The name the taskbar shows for an app id (1-8), or "" for another id. */
const char *starstruck_renderer2d_app_name(uint32_t app);
/*
 * The live disc's first screen: "Try it now" and "Install to this PC" as
 * two glass tiles (STARSTRUCK_LIVE_CHOICE_* from live_welcome.h; the
 * focused and hovered ones are lit). The installer's placeholder screen
 * with a Back button. And the "Live mode: nothing is saved" badge, drawn
 * last over the desktop while it runs live.
 */
void starstruck_renderer2d_live_welcome(struct starstruck_renderer2d *renderer,
    uint32_t focused, uint32_t hovered);
void starstruck_renderer2d_live_install(struct starstruck_renderer2d *renderer,
    uint32_t hovered);
void starstruck_renderer2d_live_badge(struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout);
/*
 * Whole-screen pictures for the start menu's power buttons, drawn over the
 * night wallpaper: a message card ("Restarting", "Shutting down", "It's
 * now safe to turn off your PC"), and the lock screen with the account's
 * name. The lock screen says plainly that it has no password yet.
 */
void starstruck_renderer2d_message_screen(
    struct starstruck_renderer2d *renderer, const char *title,
    const char *line);
void starstruck_renderer2d_lock_screen(
    struct starstruck_renderer2d *renderer, const char *name);
/* Draws the open start menu at the layout's rectangles; no-op when closed. */
void starstruck_renderer2d_start_menu(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout);
void starstruck_renderer2d_aero_window(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const char *title);
void starstruck_renderer2d_pointer_cursor(
    struct starstruck_renderer2d *renderer, int32_t x, int32_t y);

#endif
