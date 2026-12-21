#ifndef STARSTRUCK_X86_64_SETUP_SCREEN_H
#define STARSTRUCK_X86_64_SETUP_SCREEN_H

#include <stdint.h>
#include "renderer2d.h"

/*
 * First-boot setup screens (docs/security/FIRST_BOOT_SETUP.md section 3),
 * shown full screen before the desktop. The screen order and the Back,
 * Next, Skip, Change and Finish rules come from the Rust flow
 * (rust/kernel/src/setup_flow.rs, through setup_ffi.rs); the name rules from
 * rust/kernel/src/account_names.rs. This file draws the screens and turns
 * clicks and keys into flow actions. All state lives in one struct: no heap.
 *
 * Setup itself is not saved yet: there is no setup record, account store or
 * privileged broker, so setup runs again on the next boot and the account
 * lasts until restart. The screens say so. With a user data disk, the
 * desktop already saves the Privacy switches, so those are kept.
 *
 * The look is deliberately plain. The Desktop area owns the glass style and
 * can restyle these screens later without touching the rules.
 */

#define STARSTRUCK_SETUP_FLOW_STORAGE_BYTES 16U
#define STARSTRUCK_SETUP_DISPLAY_MAX 64U
#define STARSTRUCK_SETUP_USER_MAX 32U
#define STARSTRUCK_SETUP_PASSWORD_MAX 64U
/* A password shorter than this is refused. */
#define STARSTRUCK_SETUP_PASSWORD_MIN 4U

enum starstruck_setup_screen_number {
    STARSTRUCK_SETUP_WELCOME = 1,
    STARSTRUCK_SETUP_REGION_TIME = 2,
    STARSTRUCK_SETUP_NETWORK = 3,
    STARSTRUCK_SETUP_ACCOUNT = 4,
    STARSTRUCK_SETUP_PRIVACY = 5,
    STARSTRUCK_SETUP_FYXA = 6,
    STARSTRUCK_SETUP_UPDATES = 7,
    STARSTRUCK_SETUP_REVIEW = 8
};

/* Text fields on the account screen, in Tab order. */
enum starstruck_setup_field {
    STARSTRUCK_SETUP_FIELD_DISPLAY = 0,
    STARSTRUCK_SETUP_FIELD_USER,
    STARSTRUCK_SETUP_FIELD_PASSWORD,
    STARSTRUCK_SETUP_FIELD_CONFIRM,
    STARSTRUCK_SETUP_FIELD_COUNT
};

/* What the owner chose. Defaults are etc/starstruckos/setup-defaults.conf. */
struct starstruck_setup_choices {
    uint8_t time_zone;             /* Settings' time zone index; TIME_ZONE=UTC */
    uint8_t network_time_sync;     /* NETWORK_TIME_SYNC=0 */
    uint8_t location_services;     /* LOCATION_SERVICES=0 */
    uint8_t diagnostic_history;    /* DIAGNOSTIC_HISTORY_LOCAL=0 */
    uint8_t fyxa_enabled;          /* FYXA_ENABLED=0 */
    uint8_t update_check;          /* UPDATE_CHECK=0 */
    uint8_t update_auto_install;   /* UPDATE_AUTO_INSTALL=0 */
    uint8_t update_recovery_point; /* UPDATE_RECOVERY_POINT=1 */
};

struct starstruck_setup_state {
    /* The Rust flow's own storage; only setup_ffi.rs reads or writes it. */
    uint64_t flow[STARSTRUCK_SETUP_FLOW_STORAGE_BYTES / 8U];
    struct starstruck_setup_choices choices;
    char display_name[STARSTRUCK_SETUP_DISPLAY_MAX + 1U];
    char user_name[STARSTRUCK_SETUP_USER_MAX + 1U];
    char password[STARSTRUCK_SETUP_PASSWORD_MAX + 1U];
    char confirm[STARSTRUCK_SETUP_PASSWORD_MAX + 1U];
    uint8_t display_length;
    uint8_t user_length;
    uint8_t password_length;
    uint8_t confirm_length;
    /* The owner typed a user name, so stop suggesting one. */
    uint8_t user_edited;
    /* A password was accepted on the account screen (and then wiped). */
    uint8_t password_set;
    uint8_t focus;
    /* Set by the kernel when a user data disk saves the Privacy switches,
     * so the screens can say those are kept; the rest is not saved yet. */
    uint8_t privacy_saved;
    /* Short line under the buttons: why Next did nothing, or 0. */
    const char *message;
};

/* Rectangles shared by drawing and clicking, relative to the screen. */
struct starstruck_setup_rect {
    int32_t x, y;
    uint32_t width, height;
};

#define STARSTRUCK_SETUP_ROWS 6U

struct starstruck_setup_layout {
    struct starstruck_setup_rect panel;
    struct starstruck_setup_rect back, skip, next;
    /* Content rows; a row's control (switch, field, Change link) sits in it. */
    struct starstruck_setup_rect rows[STARSTRUCK_SETUP_ROWS];
    /* Right-hand control inside each row (switch or small button). */
    struct starstruck_setup_rect controls[STARSTRUCK_SETUP_ROWS];
    /* Region and time: the time zone arrows. */
    struct starstruck_setup_rect zone_previous, zone_next;
};

/* The smallest screen setup draws on. */
#define STARSTRUCK_SETUP_MIN_WIDTH 480U
#define STARSTRUCK_SETUP_MIN_HEIGHT 360U

void starstruck_setup_init(struct starstruck_setup_state *state);
/* 1 to 8, or 0 if the state is not set up. */
uint32_t starstruck_setup_screen(struct starstruck_setup_state *state);
/* 1 once Finish was accepted; the choices are then final for this boot. */
int starstruck_setup_finished(struct starstruck_setup_state *state);

int starstruck_setup_layout(uint32_t width, uint32_t height,
                            struct starstruck_setup_layout *layout);

/* Draw the current screen over the whole renderer. */
void starstruck_setup_draw(struct starstruck_renderer2d *renderer,
                           struct starstruck_setup_state *state);

/* A left click at (x, y) on a width x height screen. 1 if anything changed. */
int starstruck_setup_click(struct starstruck_setup_state *state,
                           uint32_t width, uint32_t height, int32_t x, int32_t y);

/*
 * A key press: ascii is the typed character (0 for none), scancode and
 * extended as the keyboard driver reports them. Tab moves between fields,
 * Enter is Next (Finish on the last screen), Backspace deletes. 1 if anything
 * changed.
 */
int starstruck_setup_key(struct starstruck_setup_state *state,
                         uint8_t ascii, uint8_t scancode, uint8_t extended,
                         uint8_t modifiers);

/* Number of time zones offered, and the name of one. */
uint32_t starstruck_setup_time_zone_count(void);
const char *starstruck_setup_time_zone_name(uint32_t index);

/* Zero the whole state, wiping names and any typed password. */
void starstruck_setup_wipe(struct starstruck_setup_state *state);

#endif
