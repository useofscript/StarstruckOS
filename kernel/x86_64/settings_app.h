#ifndef STARSTRUCK_X86_64_SETTINGS_APP_H
#define STARSTRUCK_X86_64_SETTINGS_APP_H

#include <stdint.h>
#include "renderer2d.h"

/*
 * Settings, the control panel (docs/architecture/builtin-apps.md 2.1).
 * A list of pages on the left and the chosen page on the right, drawn in
 * the app window's body. All state lives in one small struct: no heap.
 *
 * The kernel saves the choices with the rest of the desktop's user data
 * when a user data disk is attached (docs/architecture/storage.md); the
 * page only says when they will not outlast a restart.
 */

enum starstruck_settings_page {
    STARSTRUCK_SETTINGS_PAGE_SYSTEM = 0,
    /* Drawn by sound_page.c; Settings only lists it. */
    STARSTRUCK_SETTINGS_PAGE_SOUND,
    STARSTRUCK_SETTINGS_PAGE_PERSONALIZATION,
    STARSTRUCK_SETTINGS_PAGE_PRIVACY,
    STARSTRUCK_SETTINGS_PAGE_FYXA,
    /* Drawn by updates_page.c; Settings only lists it. */
    STARSTRUCK_SETTINGS_PAGE_UPDATES,
    /* Drawn by security_page.c; Settings only lists it. */
    STARSTRUCK_SETTINGS_PAGE_SECURITY,
    /* Fyxa WRAITH protections, drawn by protection_page.c. */
    STARSTRUCK_SETTINGS_PAGE_PROTECTION,
    STARSTRUCK_SETTINGS_PAGE_ACCOUNTS,
    STARSTRUCK_SETTINGS_PAGE_TIME,
    /* About StarstruckOS, with Fyxa the mascot (docs/brand/FYXA.md). */
    STARSTRUCK_SETTINGS_PAGE_ABOUT,
    STARSTRUCK_SETTINGS_PAGE_COUNT
};

/* Privacy switches, in the order the Privacy page lists them. */
enum starstruck_settings_privacy {
    STARSTRUCK_SETTINGS_CRASH_REPORT_UPLOAD = 0,
    STARSTRUCK_SETTINGS_LOCATION_SERVICES,
    STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC,
    STARSTRUCK_SETTINGS_DIAGNOSTIC_HISTORY_LOCAL,
    STARSTRUCK_SETTINGS_PRIVACY_COUNT
};

/* Body layout, relative to the window body's top-left corner. */
#define STARSTRUCK_SETTINGS_SIDEBAR_X 8
#define STARSTRUCK_SETTINGS_SIDEBAR_WIDTH 124U
#define STARSTRUCK_SETTINGS_NAV_Y 30
/* 20 px rows (18 px pill, 2 px gap) keep all eleven pages inside the
   default 258 px window body. */
#define STARSTRUCK_SETTINGS_NAV_STEP 20
#define STARSTRUCK_SETTINGS_NAV_HEIGHT 18U
#define STARSTRUCK_SETTINGS_CONTENT_X 146
#define STARSTRUCK_SETTINGS_ROW_Y 44
#define STARSTRUCK_SETTINGS_ROW_STEP 34
#define STARSTRUCK_SETTINGS_SWITCH_WIDTH 34U
#define STARSTRUCK_SETTINGS_SWITCH_HEIGHT 16U
/* The smallest body the app draws into; the default window is larger. */
#define STARSTRUCK_SETTINGS_MIN_WIDTH 400U
#define STARSTRUCK_SETTINGS_MIN_HEIGHT 240U

struct starstruck_settings_state {
    uint8_t page;
    uint8_t privacy[STARSTRUCK_SETTINGS_PRIVACY_COUNT];
    /* Days the local diagnostic history is kept once turned on (default 14). */
    uint8_t diagnostic_history_days;
    /* Index into the Time and language page's zone list (UTC at boot). */
    uint8_t time_zone;
    /* Accounts: ask for a password at sign-in (PASSWORD_REQUIRED=1). */
    uint8_t password_required;
    /* Personalization: glass level and accent colour (indexes). */
    uint8_t glass;
    uint8_t accent;
    /* Set once anything was changed, so the page can say it is not saved. */
    uint8_t changed;
};

/* Facts the System page shows, filled in by the kernel before each draw. */
struct starstruck_settings_info {
    uint64_t memory_total_kib;
    uint64_t memory_used_kib;
    uint32_t screen_width;
    uint32_t screen_height;
    uint64_t uptime_seconds;
    /* 1 when changes are saved to a user data disk and kept after restart. */
    uint8_t keeps_after_restart;
    /* 1 in live mode (started from the live disc): nothing is kept. */
    uint8_t live_mode;
};

/*
 * The note shown under a changed setting when it will not be kept, or 0
 * when it will be (info may be 0: nothing is known, so nothing is kept).
 */
const char *starstruck_settings_unsaved_note(const struct starstruck_settings_info *info);

/* Start with the first-boot defaults (etc/starstruckos/setup-defaults.conf). */
void starstruck_settings_init(struct starstruck_settings_state *state);

/* Draw the app into the window body at (x, y), width x height pixels. */
void starstruck_settings_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_settings_state *state,
    const struct starstruck_settings_info *info);

/*
 * A left click at (x, y) relative to the body's top-left corner. Returns 1
 * when something changed and the window must be redrawn, else 0.
 */
int starstruck_settings_click(
    struct starstruck_settings_state *state,
    uint32_t width, uint32_t height, int32_t x, int32_t y);

/* Show a page (the sound menu's Advanced link opens Sound). 1 if valid. */
int starstruck_settings_show_page(struct starstruck_settings_state *state,
                                  uint32_t page);

/*
 * Time and language. Zones are fixed offsets from UTC for now (no summer
 * time); the clock that uses them waits for the kernel to read the PC's
 * clock chip (builtin-apps.md 3.1).
 */
#define STARSTRUCK_SETTINGS_TIME_ZONE_COUNT 18U
#define STARSTRUCK_SETTINGS_TIME_ZONE_UTC 7U
/* The zone's name, such as "UTC+01:00 Berlin, Paris"; "" if out of range. */
const char *starstruck_settings_time_zone_name(uint32_t zone);
/* The zone's offset from UTC in minutes (New York is -300). */
int32_t starstruck_settings_time_zone_offset(uint32_t zone);

/*
 * Personalization. Glass levels follow the render tiers in
 * docs/architecture/desktop-glass.md 3.4; "Full glass" needs a graphics
 * driver with blending, so it is not offered yet. The desktop can read
 * the choice from the state's glass field once tiers exist (desktop-glass.md
 * step 8); Settings itself already uses the accent colour.
 */
enum starstruck_settings_glass_level {
    STARSTRUCK_SETTINGS_GLASS_NORMAL = 0,
    STARSTRUCK_SETTINGS_GLASS_LOW_POWER,
    STARSTRUCK_SETTINGS_GLASS_COUNT
};
#define STARSTRUCK_SETTINGS_ACCENT_COUNT 6U
const char *starstruck_settings_glass_name(uint32_t glass);
const char *starstruck_settings_accent_name(uint32_t accent);
/* The accent's colour as 0xRRGGBB; the default sky blue if out of range. */
uint32_t starstruck_settings_accent_rgb(uint32_t accent);

/* Short helpers the draw code and the tests share. */
const char *starstruck_settings_page_name(uint32_t page);
/* Write "1234 MIB" style text (NUL-terminated); returns its length. */
uint32_t starstruck_settings_format_mib(uint64_t kib, char *out, uint32_t capacity);
/* Write "3:07:42" (hours not padded) for an uptime in seconds; same return. */
uint32_t starstruck_settings_format_uptime(uint64_t seconds, char *out, uint32_t capacity);

#endif
