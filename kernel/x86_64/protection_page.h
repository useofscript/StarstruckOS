#ifndef STARSTRUCK_X86_64_PROTECTION_PAGE_H
#define STARSTRUCK_X86_64_PROTECTION_PAGE_H

#include <stddef.h>
#include <stdint.h>
#include "renderer2d.h"

/*
 * Settings > Protection: the Fyxa WRAITH protection settings
 * (docs/security/WRAITH.md section 9, WRAITH_PROTECTIONS.md section 6).
 * Drawn into the Settings content area at (x, y), width x height;
 * coordinates below are relative to that area.
 *
 * A status card ("You're protected" or "Needs attention: ... is off" with
 * Turn on), then the five protections, each a name, a switch and its
 * description. Turning one off shows its "Are you sure?" warning (Keep it on
 * is the default), then the password step. Turning one on never asks.
 *
 * Every rule and every text comes from rust/wraith/src/settings.rs through
 * rust/kernel/src/wraith_ffi.rs; this page only draws them and passes the
 * owner's presses back. Times are seconds since boot.
 */

#define STARSTRUCK_PROTECTION_COUNT 5U
#define STARSTRUCK_WRAITH_PAGE_STORAGE_BYTES 192U
#define STARSTRUCK_PROTECTION_PASSWORD_MAX 64U

/* Rows start below the Settings heading, like the other pages. */
#define STARSTRUCK_PROTECTION_TOP 44
#define STARSTRUCK_PROTECTION_CARD_HEIGHT 46U
#define STARSTRUCK_PROTECTION_BUTTON_HEIGHT 20U
#define STARSTRUCK_PROTECTION_SCROLL_WIDTH 20U
#define STARSTRUCK_PROTECTION_SCROLL_HEIGHT 14U
/* How far one press of a scroll button moves the list. */
#define STARSTRUCK_PROTECTION_SCROLL_STEP 40

/* The protections, in screen order (settings::ALL). */
enum starstruck_protection {
    STARSTRUCK_PROTECTION_REAL_TIME = 0,
    STARSTRUCK_PROTECTION_UNWANTED_APPS,
    STARSTRUCK_PROTECTION_BEHAVIOR,
    STARSTRUCK_PROTECTION_CHECK_APPS,
    STARSTRUCK_PROTECTION_CHECK_DOWNLOADS
};

/* Lengths of time for turning off (settings::OffFor). */
enum starstruck_protection_off_for {
    STARSTRUCK_PROTECTION_OFF_ONE_HOUR = 0,
    STARSTRUCK_PROTECTION_OFF_UNTIL_RESTART = 1,
    STARSTRUCK_PROTECTION_OFF_UNTIL_TURNED_ON = 2
};

/* What sits over the list. */
enum starstruck_protection_stage {
    STARSTRUCK_PROTECTION_STAGE_LIST = 0,
    /* "Turn off ...?" with Keep it on (default) and Turn off. */
    STARSTRUCK_PROTECTION_STAGE_WARNING,
    /* The password step after Turn off. */
    STARSTRUCK_PROTECTION_STAGE_PASSWORD,
    /* A short note on why nothing was turned off, with OK. */
    STARSTRUCK_PROTECTION_STAGE_MESSAGE
};

enum starstruck_protection_message {
    STARSTRUCK_PROTECTION_MESSAGE_NONE = 0,
    /* Nothing can check the owner's password yet. */
    STARSTRUCK_PROTECTION_MESSAGE_CANNOT_CHECK,
    STARSTRUCK_PROTECTION_MESSAGE_WRONG_PASSWORD,
    /* Settings changed while the warning was open (settings.rs rule 5). */
    STARSTRUCK_PROTECTION_MESSAGE_STALE
};

/* What a password check says. */
enum starstruck_protection_password {
    STARSTRUCK_PROTECTION_PASSWORD_CANNOT_CHECK = 0,
    STARSTRUCK_PROTECTION_PASSWORD_RIGHT,
    STARSTRUCK_PROTECTION_PASSWORD_WRONG
};

/*
 * Checks the owner's password. NULL means nothing can check one yet, and
 * then nothing is turned off. The typed text is wiped right after.
 */
typedef uint32_t (*starstruck_protection_password_check)(const char *password,
                                                         size_t length);

struct starstruck_protection_page {
    /* settings.rs state, touched only through wraith_ffi.rs. */
    uint64_t storage[STARSTRUCK_WRAITH_PAGE_STORAGE_BYTES / 8U];
    starstruck_protection_password_check check_password;
    /* Pixels the list is scrolled down by. */
    int32_t scroll;
    uint8_t stage;
    uint8_t message;
    /* The protection the warning or message is about. */
    uint8_t protection;
    uint8_t password_length;
    char password[STARSTRUCK_PROTECTION_PASSWORD_MAX + 1U];
};

/* Everything on, no warning, top of the list. */
void starstruck_protection_page_init(struct starstruck_protection_page *page);

void starstruck_protection_page_draw(struct starstruck_renderer2d *renderer,
                                     int32_t x, int32_t y,
                                     uint32_t width, uint32_t height,
                                     uint32_t accent,
                                     const struct starstruck_protection_page *page,
                                     uint64_t now);

/* A left click at (x, y) in the area. Returns 1 when the page must redraw. */
int starstruck_protection_page_click(struct starstruck_protection_page *page,
                                     uint32_t width, uint32_t height,
                                     int32_t x, int32_t y, uint64_t now);

/*
 * A key while a warning, password step or message is open: Esc keeps the
 * protection on, Enter presses the highlighted button (Keep it on on the
 * warning), typing goes in the password box. Returns 1 when the key was
 * used (then the page must redraw); 0 when no step is open.
 */
int starstruck_protection_page_key(struct starstruck_protection_page *page,
                                   uint8_t ascii, uint8_t scancode,
                                   uint8_t extended, uint8_t modifiers,
                                   uint64_t now);

/* Closes an open warning, password step or message: nothing changes. */
void starstruck_protection_page_cancel(struct starstruck_protection_page *page);

/* Ends timed pauses whose hour is up. Returns 1 when anything came back. */
int starstruck_protection_page_tick(struct starstruck_protection_page *page,
                                    uint64_t now);

/* Bit i set when protection i is off (0: "You're protected"). */
uint32_t starstruck_protection_page_off_mask(const struct starstruck_protection_page *page,
                                             uint64_t now);

/* Where things sit, for tests and hit testing (relative to the area). */
int starstruck_protection_page_switch_rect(uint32_t width, uint32_t height,
                                           const struct starstruck_protection_page *page,
                                           uint32_t protection, uint64_t now,
                                           int32_t *x, int32_t *y);
int starstruck_protection_page_turn_on_rect(uint32_t width, uint32_t height,
                                            const struct starstruck_protection_page *page,
                                            uint64_t now, int32_t *x, int32_t *y,
                                            uint32_t *button_width);

/* Buttons and choices in the open step. */
enum starstruck_protection_dialog_button {
    /* Warning: Keep it on. Password: Cancel. Message: OK. */
    STARSTRUCK_PROTECTION_DIALOG_SAFE = 0,
    /* Warning and password: Turn off. */
    STARSTRUCK_PROTECTION_DIALOG_TURN_OFF,
    /* Warning for real-time protection: the three lengths of time. */
    STARSTRUCK_PROTECTION_DIALOG_CHOICE_0,
    STARSTRUCK_PROTECTION_DIALOG_CHOICE_1,
    STARSTRUCK_PROTECTION_DIALOG_CHOICE_2
};
int starstruck_protection_page_dialog_rect(uint32_t width, uint32_t height,
                                           const struct starstruck_protection_page *page,
                                           uint32_t button, int32_t *x, int32_t *y,
                                           uint32_t *button_width, uint32_t *button_height);

/* Rust side (rust/kernel/src/wraith_ffi.rs). */
void starstruck_wraith_page_init(uint8_t *storage);
uint32_t starstruck_wraith_page_standing(uint8_t *storage, uint32_t protection,
                                         uint64_t now, uint64_t *seconds_left);
uint32_t starstruck_wraith_page_off_mask(uint8_t *storage, uint64_t now);
uint32_t starstruck_wraith_page_request_turn_off(uint8_t *storage, uint32_t protection,
                                                 uint32_t off_for, uint64_t now);
uint32_t starstruck_wraith_page_confirm_turn_off(uint8_t *storage, uint32_t password_ok,
                                                 uint64_t now);
void starstruck_wraith_page_keep_on(uint8_t *storage);
uint32_t starstruck_wraith_page_warning(uint8_t *storage, uint32_t *protection,
                                        uint32_t *off_for);
uint32_t starstruck_wraith_page_turn_on(uint8_t *storage, uint32_t protection, uint64_t now);
uint32_t starstruck_wraith_page_tick(uint8_t *storage, uint64_t now);
uint32_t starstruck_wraith_off_choices(uint32_t protection, uint32_t *out, uint32_t capacity);
size_t starstruck_wraith_text(uint32_t kind, uint32_t item, char *out, size_t capacity);

#define STARSTRUCK_WRAITH_OK 0U
#define STARSTRUCK_WRAITH_ERROR_ALREADY_OFF 1U
#define STARSTRUCK_WRAITH_ERROR_NOT_OFFERED 2U
#define STARSTRUCK_WRAITH_ERROR_STALE_WARNING 3U
#define STARSTRUCK_WRAITH_ERROR_PASSWORD_NEEDED 4U
#define STARSTRUCK_WRAITH_ERROR_NO_WARNING 5U

#define STARSTRUCK_WRAITH_STANDING_ON 0U
#define STARSTRUCK_WRAITH_STANDING_OFF_FOR_SECONDS 1U
#define STARSTRUCK_WRAITH_STANDING_OFF_UNTIL_RESTART 2U
#define STARSTRUCK_WRAITH_STANDING_OFF_UNTIL_TURNED_ON 3U

#define STARSTRUCK_WRAITH_TEXT_NAME 0U
#define STARSTRUCK_WRAITH_TEXT_DESCRIPTION 1U
#define STARSTRUCK_WRAITH_TEXT_WARNING_TITLE 2U
#define STARSTRUCK_WRAITH_TEXT_WARNING_TEXT 3U
#define STARSTRUCK_WRAITH_TEXT_OFF_LABEL 4U
#define STARSTRUCK_WRAITH_TEXT_KEEP_BUTTON 5U
#define STARSTRUCK_WRAITH_TEXT_TURN_OFF_BUTTON 6U
#define STARSTRUCK_WRAITH_TEXT_PRODUCT_NAME 7U

#endif
