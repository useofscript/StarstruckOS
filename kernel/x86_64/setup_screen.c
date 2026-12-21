#include "setup_screen.h"
#include "settings_app.h"

#include <stddef.h>

/* Rust: rust/kernel/src/setup_ffi.rs. */
uint32_t starstruck_setup_flow_init(uint8_t *storage);
uint32_t starstruck_setup_flow_screen(uint8_t *storage);
uint32_t starstruck_setup_flow_finished(uint8_t *storage);
uint32_t starstruck_setup_flow_can_skip(uint8_t *storage);
uint32_t starstruck_setup_flow_can_go_back(uint8_t *storage);
uint32_t starstruck_setup_flow_note_input(uint8_t *storage);
void starstruck_setup_flow_note_password_typed(uint8_t *storage);
uint32_t starstruck_setup_flow_handle(uint8_t *storage, uint32_t action,
                                      uint32_t target, uint32_t ready,
                                      uint32_t *effects_out);
uint32_t starstruck_check_user_name(const uint8_t *bytes, size_t length);
uint32_t starstruck_check_display_name(const uint8_t *bytes, size_t length);
size_t starstruck_suggest_user_name(const uint8_t *display, size_t length,
                                    uint8_t *out, size_t capacity);

#define EFFECT_HASH_PASSWORD (1U << 1)
#define EFFECT_WIPE_PASSWORD (1U << 2)
#define EFFECT_RESET_SCREEN (1U << 3)
#define EFFECT_RESET_SHIFT 8U

#define ACTION_NEXT 1U
#define ACTION_BACK 2U
#define ACTION_SKIP 3U
#define ACTION_CHANGE 4U
#define ACTION_FINISH 5U

#define ERROR_NOT_READY 1U
#define ERROR_PASSWORD_MISSING 2U

#define NAME_OK 0U
#define NAME_EMPTY 1U
#define NAME_TOO_LONG 2U
#define NAME_BAD_FIRST_CHAR 3U
#define NAME_BAD_CHAR 4U
#define NAME_BAD_LAST_CHAR 5U
#define NAME_RESERVED 6U
#define NAME_BLANK 7U

#define INK 0x1B3A52U
#define MUTED 0x6A8399U
#define ACCENT 0x2F7FC8U
#define WARN 0xB0502AU
#define SWITCH_ON 0x3A8EDBU
#define SWITCH_OFF 0xB8CCDBU
#define FIELD 0xFFFFFFU
#define FIELD_EDGE 0x9FC3DCU
#define DIVIDER 0x9FC3DCU

#define ROW_STEP 28
#define ROW_HEIGHT 24U
#define SWITCH_W 34U
#define SWITCH_H 16U

#define TIME_ZONE_COUNT STARSTRUCK_SETTINGS_TIME_ZONE_COUNT

static const char *const screen_titles[9] = {
    "",
    "Welcome",
    "Region and time",
    "Network",
    "Your account",
    "Privacy",
    "Fyxa",
    "Updates and recovery",
    "Review"
};

uint32_t starstruck_setup_time_zone_count(void)
{
    return TIME_ZONE_COUNT;
}

/* The same list as Settings > Time and language. */
const char *starstruck_setup_time_zone_name(uint32_t index)
{
    return starstruck_settings_time_zone_name(index);
}

static uint8_t *flow(struct starstruck_setup_state *state)
{
    return (uint8_t *)state->flow;
}

static void wipe_bytes(void *memory, size_t length)
{
    volatile uint8_t *bytes = (volatile uint8_t *)memory;
    while (length-- != 0U)
        *bytes++ = 0U;
}

static void wipe_passwords(struct starstruck_setup_state *state)
{
    wipe_bytes(state->password, sizeof(state->password));
    wipe_bytes(state->confirm, sizeof(state->confirm));
    state->password_length = 0U;
    state->confirm_length = 0U;
}

void starstruck_setup_wipe(struct starstruck_setup_state *state)
{
    if (state != NULL)
        wipe_bytes(state, sizeof(*state));
}

static void default_choices(struct starstruck_setup_choices *choices)
{
    choices->time_zone = (uint8_t)STARSTRUCK_SETTINGS_TIME_ZONE_UTC; /* TIME_ZONE=UTC */
    choices->network_time_sync = 0U;
    choices->location_services = 0U;
    choices->diagnostic_history = 0U;
    choices->fyxa_enabled = 0U;
    choices->update_check = 0U;
    choices->update_auto_install = 0U;
    choices->update_recovery_point = 1U;
}

/* Skip puts a screen back to its defaults. */
static void reset_screen(struct starstruck_setup_state *state, uint32_t screen)
{
    struct starstruck_setup_choices defaults;
    default_choices(&defaults);
    switch (screen) {
    case STARSTRUCK_SETUP_REGION_TIME:
        state->choices.time_zone = defaults.time_zone;
        state->choices.network_time_sync = defaults.network_time_sync;
        break;
    case STARSTRUCK_SETUP_PRIVACY:
        state->choices.location_services = defaults.location_services;
        state->choices.diagnostic_history = defaults.diagnostic_history;
        break;
    case STARSTRUCK_SETUP_FYXA:
        state->choices.fyxa_enabled = defaults.fyxa_enabled;
        break;
    case STARSTRUCK_SETUP_UPDATES:
        state->choices.update_check = defaults.update_check;
        state->choices.update_auto_install = defaults.update_auto_install;
        state->choices.update_recovery_point = defaults.update_recovery_point;
        break;
    default:
        break;
    }
}

void starstruck_setup_init(struct starstruck_setup_state *state)
{
    if (state == NULL)
        return;
    starstruck_setup_wipe(state);
    (void)starstruck_setup_flow_init(flow(state));
    default_choices(&state->choices);
    state->focus = STARSTRUCK_SETUP_FIELD_DISPLAY;
    state->message = NULL;
}

uint32_t starstruck_setup_screen(struct starstruck_setup_state *state)
{
    return state != NULL ? starstruck_setup_flow_screen(flow(state)) : 0U;
}

int starstruck_setup_finished(struct starstruck_setup_state *state)
{
    return state != NULL && starstruck_setup_flow_finished(flow(state)) != 0U;
}

int starstruck_setup_layout(uint32_t width, uint32_t height,
                            struct starstruck_setup_layout *layout)
{
    uint32_t i;
    struct starstruck_setup_rect *panel;
    if (layout == NULL || width < STARSTRUCK_SETUP_MIN_WIDTH ||
        height < STARSTRUCK_SETUP_MIN_HEIGHT)
        return 0;
    panel = &layout->panel;
    panel->width = width - 32U < 620U ? width - 32U : 620U;
    panel->height = height - 32U < 400U ? height - 32U : 400U;
    panel->x = (int32_t)((width - panel->width) / 2U);
    panel->y = (int32_t)((height - panel->height) / 2U);

    for (i = 0U; i < STARSTRUCK_SETUP_ROWS; ++i) {
        struct starstruck_setup_rect *row = &layout->rows[i];
        struct starstruck_setup_rect *control = &layout->controls[i];
        row->x = panel->x + 24;
        row->y = panel->y + 76 + (int32_t)i * ROW_STEP;
        row->width = panel->width - 48U;
        row->height = ROW_HEIGHT;
        control->width = 64U;
        control->height = 20U;
        control->x = row->x + (int32_t)row->width - (int32_t)control->width;
        control->y = row->y + 2;
    }
    layout->zone_next.width = 24U;
    layout->zone_next.height = 20U;
    layout->zone_next.x = layout->rows[0].x + (int32_t)layout->rows[0].width - 24;
    layout->zone_next.y = layout->rows[0].y + 3;
    layout->zone_previous = layout->zone_next;
    layout->zone_previous.x = layout->zone_next.x - 248;

    layout->next.width = 96U;
    layout->next.height = 28U;
    layout->next.x = panel->x + (int32_t)panel->width - 24 - 96;
    layout->next.y = panel->y + (int32_t)panel->height - 64;
    layout->skip = layout->next;
    layout->skip.width = 80U;
    layout->skip.x = layout->next.x - 8 - 80;
    layout->back = layout->skip;
    layout->back.x = panel->x + 24;
    return 1;
}

static int inside(const struct starstruck_setup_rect *rect, int32_t x, int32_t y)
{
    return x >= rect->x && y >= rect->y &&
        x < rect->x + (int32_t)rect->width && y < rect->y + (int32_t)rect->height;
}

/* Why the account screen is not ready, or NULL when it is. */
static const char *account_problem(struct starstruck_setup_state *state)
{
    uint32_t code = starstruck_check_display_name(
        (const uint8_t *)state->display_name, state->display_length);
    if (code == NAME_EMPTY || code == NAME_BLANK)
        return "Type a display name. A nickname is fine.";
    if (code == NAME_TOO_LONG)
        return "The display name is too long (64 characters at most).";
    if (code != NAME_OK)
        return "The display name has a character that isn't allowed.";
    code = starstruck_check_user_name(
        (const uint8_t *)state->user_name, state->user_length);
    switch (code) {
    case NAME_OK:
        break;
    case NAME_EMPTY:
        return "Type a user name.";
    case NAME_TOO_LONG:
        return "The user name is too long (32 characters at most).";
    case NAME_BAD_FIRST_CHAR:
        return "Start the user name with a small letter (a to z).";
    case NAME_BAD_LAST_CHAR:
        return "The user name can't end with '-'.";
    case NAME_RESERVED:
        return "That user name belongs to the system. Pick another.";
    default:
        return "User names use small letters, digits, '_' and '-' only.";
    }
    if (state->password_length == 0U && state->confirm_length == 0U &&
        state->password_set != 0U)
        return NULL;
    if (state->password_length < STARSTRUCK_SETUP_PASSWORD_MIN)
        return "Type a password of at least 4 characters.";
    if (state->password_length != state->confirm_length) {
        return "The two passwords don't match.";
    } else {
        uint32_t i, differ = 0U;
        for (i = 0U; i < state->password_length; ++i)
            differ |= (uint32_t)(state->password[i] ^ state->confirm[i]);
        if (differ != 0U)
            return "The two passwords don't match.";
    }
    return NULL;
}

static int screen_ready(struct starstruck_setup_state *state, uint32_t screen)
{
    if (screen == STARSTRUCK_SETUP_ACCOUNT)
        return account_problem(state) == NULL;
    return 1;
}

static void apply_effects(struct starstruck_setup_state *state, uint32_t fx)
{
    if ((fx & EFFECT_HASH_PASSWORD) != 0U) {
        /*
         * No sign-in screen or account store exists yet, so there is
         * nothing to check a hash against: keep only the fact that a
         * password was set and wipe what was typed. Hashing with Argon2id
         * (FIRST_BOOT_SETUP.md 4.1) comes with the account store.
         */
        state->password_set = 1U;
        wipe_passwords(state);
    }
    if ((fx & EFFECT_WIPE_PASSWORD) != 0U)
        wipe_passwords(state);
    if ((fx & EFFECT_RESET_SCREEN) != 0U)
        reset_screen(state, (fx >> EFFECT_RESET_SHIFT) & 0xFFU);
}

static int run_action(struct starstruck_setup_state *state, uint32_t action,
                      uint32_t target)
{
    uint32_t screen = starstruck_setup_screen(state);
    uint32_t fx = 0U, result;
    result = starstruck_setup_flow_handle(flow(state), action, target,
        (uint32_t)screen_ready(state, screen), &fx);
    if (result != 0U) {
        if (result == ERROR_NOT_READY || result == ERROR_PASSWORD_MISSING)
            state->message = screen == STARSTRUCK_SETUP_ACCOUNT ?
                account_problem(state) : "Finish this screen first.";
        return state->message != NULL;
    }
    apply_effects(state, fx);
    state->message = NULL;
    state->focus = STARSTRUCK_SETUP_FIELD_DISPLAY;
    return 1;
}

static void suggest_user(struct starstruck_setup_state *state)
{
    size_t length;
    if (state->user_edited != 0U)
        return;
    length = starstruck_suggest_user_name((const uint8_t *)state->display_name,
        state->display_length, (uint8_t *)state->user_name,
        sizeof(state->user_name));
    state->user_length = (uint8_t)length;
    if (state->display_length == 0U) {
        state->user_name[0] = '\0';
        state->user_length = 0U;
    }
}

/* ---- Drawing ---------------------------------------------------------- */

static void draw_switch(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint8_t on)
{
    uint32_t knob = SWITCH_H - 4U;
    starstruck_renderer2d_round_rect(renderer, x, y, SWITCH_W, SWITCH_H,
        SWITCH_H / 2U, on != 0U ? SWITCH_ON : SWITCH_OFF, 255U);
    starstruck_renderer2d_round_rect(renderer,
        on != 0U ? x + (int32_t)(SWITCH_W - knob) - 2 : x + 2,
        y + 2, knob, knob, knob / 2U, 0xFFFFFFU, 255U);
}

static void draw_button(struct starstruck_renderer2d *renderer,
                        const struct starstruck_setup_rect *rect,
                        const char *label, int primary)
{
    uint32_t label_width = starstruck_renderer2d_text_width(label, 1U);
    starstruck_renderer2d_round_rect(renderer, rect->x, rect->y,
        rect->width, rect->height, 6U, primary ? ACCENT : 0xE3EEF6U, 255U);
    starstruck_renderer2d_text(renderer,
        rect->x + (int32_t)((rect->width - (label_width < rect->width ?
            label_width : rect->width)) / 2U),
        rect->y + (int32_t)(rect->height / 2U) - 5,
        label, primary ? 0xFFFFFFU : INK, 1U);
}

static void draw_option(struct starstruck_renderer2d *renderer,
                        const struct starstruck_setup_rect *row,
                        const char *label, const char *note, int selected,
                        int enabled)
{
    int32_t cx = row->x + 8, cy = row->y + (int32_t)(row->height / 2U);
    starstruck_renderer2d_round_rect(renderer, row->x, row->y, row->width,
        row->height, 6U, selected ? 0xDDEEFAU : 0xF4F8FBU, 255U);
    starstruck_renderer2d_round_rect(renderer, cx, cy - 6, 12U, 12U, 6U,
        enabled ? FIELD_EDGE : SWITCH_OFF, 255U);
    if (selected)
        starstruck_renderer2d_round_rect(renderer, cx + 3, cy - 3, 6U, 6U, 3U,
            ACCENT, 255U);
    starstruck_renderer2d_text(renderer, row->x + 28, row->y + 3, label,
        enabled ? INK : MUTED, 1U);
    if (note != NULL)
        starstruck_renderer2d_text_fit(renderer, row->x + 28, row->y + 15,
            note, MUTED, 1U, row->width - 32U);
}

static void draw_switch_row(struct starstruck_renderer2d *renderer,
                            const struct starstruck_setup_layout *layout,
                            uint32_t i, const char *label, const char *note,
                            uint8_t on)
{
    const struct starstruck_setup_rect *row = &layout->rows[i];
    starstruck_renderer2d_blend(renderer, row->x, row->y - 2, row->width, 1U,
        DIVIDER, 110U);
    starstruck_renderer2d_text(renderer, row->x, row->y + 3, label, INK, 1U);
    if (note != NULL)
        starstruck_renderer2d_text_fit(renderer, row->x, row->y + 15, note,
            MUTED, 1U, row->width - SWITCH_W - 16U);
    draw_switch(renderer, row->x + (int32_t)row->width - (int32_t)SWITCH_W,
        row->y + 5, on);
}

static void draw_line(struct starstruck_renderer2d *renderer,
                      const struct starstruck_setup_layout *layout,
                      uint32_t i, int32_t offset, const char *text, uint32_t rgb)
{
    const struct starstruck_setup_rect *row = &layout->rows[i];
    starstruck_renderer2d_text_fit(renderer, row->x, row->y + offset, text,
        rgb, 1U, row->width);
}

static void draw_field(struct starstruck_renderer2d *renderer,
                       const struct starstruck_setup_rect *row,
                       const char *label, const char *value, uint32_t length,
                       int secret, int focused, const char *placeholder)
{
    char shown[STARSTRUCK_SETUP_PASSWORD_MAX + 2U];
    int32_t box_x = row->x + 136;
    uint32_t box_w = row->width - 136U, i;
    starstruck_renderer2d_text(renderer, row->x, row->y + 7, label, INK, 1U);
    starstruck_renderer2d_round_rect(renderer, box_x, row->y + 1, box_w, 22U,
        4U, focused ? ACCENT : FIELD_EDGE, 255U);
    starstruck_renderer2d_round_rect(renderer, box_x + 1, row->y + 2,
        box_w - 2U, 20U, 3U, FIELD, 255U);
    if (length == 0U && placeholder != NULL && !focused) {
        starstruck_renderer2d_text_fit(renderer, box_x + 6, row->y + 7,
            placeholder, MUTED, 1U, box_w - 12U);
        return;
    }
    for (i = 0U; i < length && i < STARSTRUCK_SETUP_PASSWORD_MAX; ++i)
        shown[i] = secret ? '*' : value[i];
    if (focused)
        shown[i++] = '|';
    shown[i] = '\0';
    starstruck_renderer2d_text_fit(renderer, box_x + 6, row->y + 7, shown,
        INK, 1U, box_w - 12U);
}

static const char *on_off(uint8_t value)
{
    return value != 0U ? "on" : "off";
}

static void draw_review(struct starstruck_renderer2d *renderer,
                        struct starstruck_setup_state *state,
                        const struct starstruck_setup_layout *layout)
{
    static const char *const labels[6] = {
        "Region and time", "Network", "Account", "Privacy", "Fyxa", "Updates"
    };
    char text[160];
    uint32_t i;
    for (i = 0U; i < 6U; ++i) {
        const struct starstruck_setup_rect *row = &layout->rows[i];
        uint32_t n = 0U;
        const char *parts[6] = { 0 };
        uint32_t p;
        switch (i) {
        case 0:
            parts[0] = starstruck_setup_time_zone_name(state->choices.time_zone);
            parts[1] = ", network time ";
            parts[2] = on_off(state->choices.network_time_sync);
            break;
        case 1:
            parts[0] = "Stay offline";
            break;
        case 2:
            parts[0] = state->display_name;
            parts[1] = " (";
            parts[2] = state->user_name;
            parts[3] = "), password set";
            break;
        case 3:
            parts[0] = "Location ";
            parts[1] = on_off(state->choices.location_services);
            parts[2] = ", diagnostic history ";
            parts[3] = on_off(state->choices.diagnostic_history);
            break;
        case 4:
            parts[0] = state->choices.fyxa_enabled != 0U ? "On" : "Not now";
            break;
        default:
            parts[0] = "Check ";
            parts[1] = on_off(state->choices.update_check);
            parts[2] = ", auto install ";
            parts[3] = on_off(state->choices.update_auto_install);
            parts[4] = ", recovery point ";
            parts[5] = on_off(state->choices.update_recovery_point);
            break;
        }
        for (p = 0U; p < 6U; ++p) {
            const char *s = parts[p];
            while (s != NULL && *s != '\0' && n + 1U < sizeof(text))
                text[n++] = *s++;
        }
        text[n] = '\0';
        starstruck_renderer2d_blend(renderer, row->x, row->y - 2, row->width,
            1U, DIVIDER, 110U);
        starstruck_renderer2d_text(renderer, row->x, row->y + 3, labels[i],
            MUTED, 1U);
        starstruck_renderer2d_text_fit(renderer, row->x, row->y + 15, text,
            INK, 1U, row->width - layout->controls[i].width - 12U);
        draw_button(renderer, &layout->controls[i], "Change", 0);
    }
}

void starstruck_setup_draw(struct starstruck_renderer2d *renderer,
                           struct starstruck_setup_state *state)
{
    struct starstruck_setup_layout layout;
    const struct starstruck_setup_rect *panel;
    uint32_t screen, width, height;
    char step[48];
    uint32_t n;
    const char *prefix = "Step ";

    if (renderer == NULL || renderer->info == NULL || state == NULL)
        return;
    width = renderer->info->width;
    height = renderer->info->height;
    starstruck_renderer2d_gradient(renderer, 0x1F6FB2U, 0x0B2A4AU);
    if (!starstruck_setup_layout(width, height, &layout)) {
        starstruck_renderer2d_text(renderer, 16, 16,
            "Setup needs a screen of at least 480 x 360.", 0xFFFFFFU, 1U);
        return;
    }
    screen = starstruck_setup_screen(state);
    if (screen < 1U || screen > 8U)
        return;
    panel = &layout.panel;
    starstruck_renderer2d_round_rect(renderer, panel->x, panel->y,
        panel->width, panel->height, 12U, 0xFAFDFFU, 245U);

    n = 0U;
    while (*prefix != '\0')
        step[n++] = *prefix++;
    step[n++] = (char)('0' + screen);
    prefix = " of 8 - Set up StarstruckOS";
    while (*prefix != '\0' && n + 1U < sizeof(step))
        step[n++] = *prefix++;
    step[n] = '\0';
    starstruck_renderer2d_text(renderer, panel->x + 24, panel->y + 20, step,
        ACCENT, 1U);
    starstruck_renderer2d_text(renderer, panel->x + 24, panel->y + 40,
        screen_titles[screen], INK, 2U);

    switch (screen) {
    case STARSTRUCK_SETUP_WELCOME:
        draw_line(renderer, &layout, 0, 3, "Let's get this PC ready. It takes about a minute.", INK);
        draw_line(renderer, &layout, 1, 3, "Language: English. Keyboard: US.", INK);
        draw_line(renderer, &layout, 1, 15, "More languages and layouts come in a later version.", MUTED);
        draw_line(renderer, &layout, 2, 3, "You get a local account on this PC. No email, phone", INK);
        draw_line(renderer, &layout, 2, 15, "number or online account is asked for.", INK);
        draw_line(renderer, &layout, 3, 3, "Everything that could send data off this PC starts off.", INK);
        draw_line(renderer, &layout, 4, 3, "Accessibility options (larger text, high contrast) come", MUTED);
        draw_line(renderer, &layout, 4, 15, "in a later version.", MUTED);
        break;
    case STARSTRUCK_SETUP_REGION_TIME: {
        const struct starstruck_setup_rect *row = &layout.rows[0];
        starstruck_renderer2d_text(renderer, row->x, row->y + 7, "Time zone", INK, 1U);
        draw_button(renderer, &layout.zone_previous, "<", 0);
        draw_button(renderer, &layout.zone_next, ">", 0);
        starstruck_renderer2d_text_fit(renderer, layout.zone_previous.x + 32,
            row->y + 7, starstruck_setup_time_zone_name(state->choices.time_zone),
            INK, 1U, 208U);
        draw_switch_row(renderer, &layout, 1, "Set the clock from the internet",
            "Asks a time server on the network. Off keeps this PC offline.",
            state->choices.network_time_sync);
        break;
    }
    case STARSTRUCK_SETUP_NETWORK:
        draw_option(renderer, &layout.rows[0], "Stay offline",
            "Nothing connects. Setup never needs a connection.", 1, 1);
        draw_option(renderer, &layout.rows[1], "Connect to a network",
            "Not available yet: StarstruckOS has no network drivers.", 0, 0);
        break;
    case STARSTRUCK_SETUP_ACCOUNT:
        draw_field(renderer, &layout.rows[0], "Display name", state->display_name,
            state->display_length, 0, state->focus == STARSTRUCK_SETUP_FIELD_DISPLAY,
            "Any name, a nickname is fine");
        draw_field(renderer, &layout.rows[1], "User name", state->user_name,
            state->user_length, 0, state->focus == STARSTRUCK_SETUP_FIELD_USER, NULL);
        draw_field(renderer, &layout.rows[2], "Password", state->password,
            state->password_length, 1, state->focus == STARSTRUCK_SETUP_FIELD_PASSWORD,
            state->password_set != 0U ? "Already set (type to change)" : NULL);
        draw_field(renderer, &layout.rows[3], "Confirm password", state->confirm,
            state->confirm_length, 1, state->focus == STARSTRUCK_SETUP_FIELD_CONFIRM,
            NULL);
        draw_line(renderer, &layout, 4, 3, "There is no sign-in screen yet: the password is checked,", MUTED);
        draw_line(renderer, &layout, 4, 15, "then wiped from memory. Tab moves between boxes.", MUTED);
        break;
    case STARSTRUCK_SETUP_PRIVACY:
        draw_switch_row(renderer, &layout, 0, "Location services",
            "Lets apps ask where you are.", state->choices.location_services);
        draw_switch_row(renderer, &layout, 1, "Keep a diagnostic history",
            "Stays on this PC, kept 14 days. Not needed for recovery.",
            state->choices.diagnostic_history);
        draw_line(renderer, &layout, 2, 3, "Telemetry: none. StarstruckOS does not have any.", INK);
        draw_line(renderer, &layout, 2, 15, "Crash reports: never uploaded.", INK);
        break;
    case STARSTRUCK_SETUP_FYXA:
        draw_line(renderer, &layout, 0, 3, "Fyxa is the optional helper that works only on this PC.", INK);
        draw_line(renderer, &layout, 0, 15, "Her rule: reading is free, acting is not.", ACCENT);
        draw_option(renderer, &layout.rows[1], "Turn on Fyxa",
            "She may read system health and suggest fixes. She asks before any fix.",
            state->choices.fyxa_enabled != 0U, 1);
        draw_option(renderer, &layout.rows[2], "Not now",
            "You can turn her on later in Settings.",
            state->choices.fyxa_enabled == 0U, 1);
        draw_line(renderer, &layout, 3, 3, "Fyxa herself comes in a later version; your choice is kept", MUTED);
        draw_line(renderer, &layout, 3, 15, "for when she does.", MUTED);
        break;
    case STARSTRUCK_SETUP_UPDATES:
        draw_switch_row(renderer, &layout, 0, "Check for updates",
            "Off: you'll get a reminder after 30 days instead.",
            state->choices.update_check);
        draw_switch_row(renderer, &layout, 1, "Install updates automatically",
            "Off: nothing installs without you.", state->choices.update_auto_install);
        draw_switch_row(renderer, &layout, 2, "Make a recovery point before each update",
            "Lets you go back if an update goes wrong.",
            state->choices.update_recovery_point);
        draw_line(renderer, &layout, 3, 3, "Sentinel recovery is always there and works offline.", INK);
        break;
    default:
        draw_review(renderer, state, &layout);
        break;
    }

    if (starstruck_setup_flow_can_go_back(flow(state)) != 0U)
        draw_button(renderer, &layout.back, "Back", 0);
    if (starstruck_setup_flow_can_skip(flow(state)) != 0U)
        draw_button(renderer, &layout.skip, "Skip", 0);
    draw_button(renderer, &layout.next,
        screen == STARSTRUCK_SETUP_REVIEW ? "Finish" : "Next", 1);
    if (state->message != NULL)
        starstruck_renderer2d_text_fit(renderer, panel->x + 24,
            layout.next.y - 18, state->message, WARN, 1U, panel->width - 48U);
    starstruck_renderer2d_text_fit(renderer, panel->x + 24,
        panel->y + (int32_t)panel->height - 24,
        state->privacy_saved != 0U ?
            "Privacy choices are saved. The rest is kept until you restart for now." :
            "Kept until you restart for now: saving comes with system storage.",
        MUTED, 1U, panel->width - 48U);
}

/* ---- Input ------------------------------------------------------------ */

int starstruck_setup_click(struct starstruck_setup_state *state,
                           uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    struct starstruck_setup_layout layout;
    uint32_t screen, i;
    if (state == NULL || starstruck_setup_finished(state) ||
        !starstruck_setup_layout(width, height, &layout))
        return 0;
    screen = starstruck_setup_screen(state);
    (void)starstruck_setup_flow_note_input(flow(state));

    if (inside(&layout.next, x, y))
        return run_action(state, screen == STARSTRUCK_SETUP_REVIEW ?
            ACTION_FINISH : ACTION_NEXT, 0U);
    if (inside(&layout.skip, x, y) && starstruck_setup_flow_can_skip(flow(state)) != 0U)
        return run_action(state, ACTION_SKIP, 0U);
    if (inside(&layout.back, x, y) && starstruck_setup_flow_can_go_back(flow(state)) != 0U)
        return run_action(state, ACTION_BACK, 0U);

    switch (screen) {
    case STARSTRUCK_SETUP_REGION_TIME:
        if (inside(&layout.zone_previous, x, y)) {
            state->choices.time_zone = (uint8_t)(state->choices.time_zone == 0U ?
                TIME_ZONE_COUNT - 1U : state->choices.time_zone - 1U);
            return 1;
        }
        if (inside(&layout.zone_next, x, y)) {
            state->choices.time_zone = (uint8_t)((state->choices.time_zone + 1U) %
                TIME_ZONE_COUNT);
            return 1;
        }
        if (inside(&layout.rows[1], x, y)) {
            state->choices.network_time_sync ^= 1U;
            return 1;
        }
        break;
    case STARSTRUCK_SETUP_ACCOUNT:
        for (i = 0U; i < STARSTRUCK_SETUP_FIELD_COUNT; ++i) {
            if (inside(&layout.rows[i], x, y)) {
                state->focus = (uint8_t)i;
                return 1;
            }
        }
        break;
    case STARSTRUCK_SETUP_PRIVACY:
        if (inside(&layout.rows[0], x, y)) {
            state->choices.location_services ^= 1U;
            return 1;
        }
        if (inside(&layout.rows[1], x, y)) {
            state->choices.diagnostic_history ^= 1U;
            return 1;
        }
        break;
    case STARSTRUCK_SETUP_FYXA:
        if (inside(&layout.rows[1], x, y) || inside(&layout.rows[2], x, y)) {
            state->choices.fyxa_enabled = (uint8_t)inside(&layout.rows[1], x, y);
            return 1;
        }
        break;
    case STARSTRUCK_SETUP_UPDATES:
        if (inside(&layout.rows[0], x, y)) {
            state->choices.update_check ^= 1U;
            return 1;
        }
        if (inside(&layout.rows[1], x, y)) {
            state->choices.update_auto_install ^= 1U;
            return 1;
        }
        if (inside(&layout.rows[2], x, y)) {
            state->choices.update_recovery_point ^= 1U;
            return 1;
        }
        break;
    case STARSTRUCK_SETUP_REVIEW:
        for (i = 0U; i < 6U; ++i)
            if (inside(&layout.controls[i], x, y))
                return run_action(state, ACTION_CHANGE,
                    STARSTRUCK_SETUP_REGION_TIME + i);
        break;
    default:
        break;
    }
    return 0;
}

static int edit_field(struct starstruck_setup_state *state, uint8_t ascii,
                      int backspace)
{
    char *text;
    uint8_t *length;
    uint32_t capacity;
    switch (state->focus) {
    case STARSTRUCK_SETUP_FIELD_DISPLAY:
        text = state->display_name;
        length = &state->display_length;
        capacity = STARSTRUCK_SETUP_DISPLAY_MAX;
        break;
    case STARSTRUCK_SETUP_FIELD_USER:
        text = state->user_name;
        length = &state->user_length;
        capacity = STARSTRUCK_SETUP_USER_MAX;
        break;
    case STARSTRUCK_SETUP_FIELD_PASSWORD:
        text = state->password;
        length = &state->password_length;
        capacity = STARSTRUCK_SETUP_PASSWORD_MAX;
        break;
    default:
        text = state->confirm;
        length = &state->confirm_length;
        capacity = STARSTRUCK_SETUP_PASSWORD_MAX;
        break;
    }
    if (backspace) {
        if (*length == 0U)
            return 0;
        text[--*length] = '\0';
    } else {
        if (ascii < 0x20U || ascii > 0x7EU || *length >= capacity)
            return 0;
        text[(*length)++] = (char)ascii;
        text[*length] = '\0';
    }
    if (state->focus == STARSTRUCK_SETUP_FIELD_DISPLAY) {
        suggest_user(state);
    } else if (state->focus == STARSTRUCK_SETUP_FIELD_USER) {
        state->user_edited = (uint8_t)(state->user_length != 0U);
        if (state->user_edited == 0U)
            suggest_user(state);
    } else if (state->password_length != 0U || state->confirm_length != 0U) {
        starstruck_setup_flow_note_password_typed(flow(state));
    }
    state->message = NULL;
    return 1;
}

int starstruck_setup_key(struct starstruck_setup_state *state,
                         uint8_t ascii, uint8_t scancode, uint8_t extended,
                         uint8_t modifiers)
{
    uint32_t screen;
    if (state == NULL || starstruck_setup_finished(state))
        return 0;
    screen = starstruck_setup_screen(state);
    (void)starstruck_setup_flow_note_input(flow(state));

    /* Enter: Next, or Finish on the last screen. */
    if (extended == 0U && (scancode == 0x1CU || ascii == '\n' || ascii == '\r'))
        return run_action(state, screen == STARSTRUCK_SETUP_REVIEW ?
            ACTION_FINISH : ACTION_NEXT, 0U);
    if (screen != STARSTRUCK_SETUP_ACCOUNT)
        return 0;
    /* Tab and Shift+Tab move between the boxes. */
    if (extended == 0U && (scancode == 0x0FU || ascii == '\t')) {
        if ((modifiers & 0x01U) != 0U)
            state->focus = (uint8_t)((state->focus + STARSTRUCK_SETUP_FIELD_COUNT - 1U) %
                STARSTRUCK_SETUP_FIELD_COUNT);
        else
            state->focus = (uint8_t)((state->focus + 1U) % STARSTRUCK_SETUP_FIELD_COUNT);
        return 1;
    }
    if (extended == 0U && (scancode == 0x0EU || ascii == 0x08U))
        return edit_field(state, 0U, 1);
    if ((modifiers & (0x02U | 0x04U)) != 0U)
        return 0;
    return edit_field(state, ascii, 0);
}
