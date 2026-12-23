#include "settings_app.h"
#include "mascot.h"

/* Colours shared with the start menu and Explorer. */
#define SETTINGS_INK 0x1B3A52U
#define SETTINGS_MUTED 0x4F6A80U /* about 4.8:1 on the pale pane (was 3.4:1) */
/* The chosen accent colour, set at the start of each draw. */
static uint32_t settings_accent = 0x2F7FC8U;
#define SETTINGS_ACCENT settings_accent
#define SETTINGS_PANE 0xC8E2F0U
#define SETTINGS_SWITCH_ON 0x3A8EDBU
#define SETTINGS_SWITCH_OFF 0xA9BBCAU
#define SETTINGS_TRACK 0xD5E6F1U

static const char *const page_names[STARSTRUCK_SETTINGS_PAGE_COUNT] = {
    "System", "Sound", "Personalization", "Privacy", "Fyxa",
    "Updates", "Security", "Protection", "Accounts", "Time & language", "About"
};

/* What each page not built yet will hold, so the screen is honest. */
static const char *const page_plans[STARSTRUCK_SETTINGS_PAGE_COUNT] = {
    "",
    "",
    "",
    "",
    "Whether Fyxa runs and what it may do.",
    "",
    "",
    "",
    "",
    "",
    ""
};

/* Fixed offsets, west to east. Index STARSTRUCK_SETTINGS_TIME_ZONE_UTC is
   the first-boot default (TIME_ZONE=UTC in setup-defaults.conf). */
static const struct {
    int16_t minutes;
    const char *name;
} time_zones[STARSTRUCK_SETTINGS_TIME_ZONE_COUNT] = {
    { -600, "UTC-10:00 Honolulu" },
    { -480, "UTC-08:00 Los Angeles" },
    { -420, "UTC-07:00 Denver" },
    { -360, "UTC-06:00 Chicago, Mexico City" },
    { -300, "UTC-05:00 New York, Toronto" },
    { -180, "UTC-03:00 Sao Paulo, Buenos Aires" },
    {  -60, "UTC-01:00 Azores" },
    {    0, "UTC+00:00 London, Lisbon" },
    {   60, "UTC+01:00 Berlin, Paris" },
    {  120, "UTC+02:00 Athens, Cairo" },
    {  180, "UTC+03:00 Moscow, Istanbul" },
    {  240, "UTC+04:00 Dubai" },
    {  330, "UTC+05:30 Mumbai, Delhi" },
    {  420, "UTC+07:00 Bangkok, Jakarta" },
    {  480, "UTC+08:00 Beijing, Singapore" },
    {  540, "UTC+09:00 Tokyo, Seoul" },
    {  600, "UTC+10:00 Sydney" },
    {  720, "UTC+12:00 Auckland" }
};

static const char *const privacy_names[STARSTRUCK_SETTINGS_PRIVACY_COUNT] = {
    "Send crash reports",
    "Location services",
    "Set the clock from the internet",
    "Keep a diagnostic history"
};

static const char *const privacy_notes[STARSTRUCK_SETTINGS_PRIVACY_COUNT] = {
    "Uploads a report when something crashes",
    "Lets apps ask where you are",
    "Asks a time server on the network",
    "Stays on this PC - kept for "
};

static const char *const glass_names[STARSTRUCK_SETTINGS_GLASS_COUNT] = {
    "Normal: blurred glass, redrawn only where it changed",
    "Low power: a flat tint with no blur"
};

/* Darker than the window glass so text in the accent stays readable;
   all but the default sky blue are 4.5:1 or more on the pale pane. */
static const struct {
    uint32_t rgb;
    const char *name;
} accents[STARSTRUCK_SETTINGS_ACCENT_COUNT] = {
    { 0x2F7FC8U, "Sky blue" },
    { 0x16786FU, "Teal" },
    { 0x6C4FC4U, "Violet" },
    { 0xB8325FU, "Rose" },
    { 0x9A5C00U, "Amber" },
    { 0x4A5A68U, "Graphite" }
};

const char *starstruck_settings_glass_name(uint32_t glass)
{
    return glass < STARSTRUCK_SETTINGS_GLASS_COUNT ? glass_names[glass] : "";
}

const char *starstruck_settings_accent_name(uint32_t accent)
{
    return accent < STARSTRUCK_SETTINGS_ACCENT_COUNT ? accents[accent].name : "";
}

uint32_t starstruck_settings_accent_rgb(uint32_t accent)
{
    return accents[accent < STARSTRUCK_SETTINGS_ACCENT_COUNT ? accent : 0U].rgb;
}

const char *starstruck_settings_time_zone_name(uint32_t zone)
{
    return zone < STARSTRUCK_SETTINGS_TIME_ZONE_COUNT ? time_zones[zone].name : "";
}

int32_t starstruck_settings_time_zone_offset(uint32_t zone)
{
    return zone < STARSTRUCK_SETTINGS_TIME_ZONE_COUNT ?
        (int32_t)time_zones[zone].minutes : 0;
}

const char *starstruck_settings_page_name(uint32_t page)
{
    return page < STARSTRUCK_SETTINGS_PAGE_COUNT ? page_names[page] : "";
}

void starstruck_settings_init(struct starstruck_settings_state *state)
{
    uint32_t i;
    if (state == 0)
        return;
    state->page = STARSTRUCK_SETTINGS_PAGE_SYSTEM;
    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i)
        state->privacy[i] = 0U;
    /* etc/starstruckos/setup-defaults.conf: every privacy switch starts off,
     * DIAGNOSTIC_HISTORY_DAYS=14 for when the owner turns the history on.
     * kernel/tests/settings_app_test.c checks these against that file. */
    state->diagnostic_history_days = 14U;
    state->time_zone = (uint8_t)STARSTRUCK_SETTINGS_TIME_ZONE_UTC;
    state->password_required = 1U;
    state->glass = (uint8_t)STARSTRUCK_SETTINGS_GLASS_NORMAL;
    state->accent = 0U;
    state->changed = 0U;
}

static uint32_t append_text(char *out, uint32_t capacity, uint32_t length,
                            const char *text)
{
    while (text != 0 && *text != '\0' && length + 1U < capacity)
        out[length++] = *text++;
    if (capacity != 0U)
        out[length] = '\0';
    return length;
}

static uint32_t append_number(char *out, uint32_t capacity, uint32_t length,
                              uint64_t value, uint32_t min_digits)
{
    char digits[20];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count < min_digits && count < sizeof(digits))
        digits[count++] = '0';
    while (count != 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    if (capacity != 0U)
        out[length] = '\0';
    return length;
}

uint32_t starstruck_settings_format_mib(uint64_t kib, char *out, uint32_t capacity)
{
    uint32_t length;
    if (out == 0 || capacity == 0U)
        return 0U;
    /* Round to the nearest MiB so 1023.6 MiB reads as 1024. */
    length = append_number(out, capacity, 0U, (kib + 512U) / 1024U, 1U);
    return append_text(out, capacity, length, " MiB");
}

uint32_t starstruck_settings_format_uptime(uint64_t seconds, char *out, uint32_t capacity)
{
    uint32_t length;
    if (out == 0 || capacity == 0U)
        return 0U;
    length = append_number(out, capacity, 0U, seconds / 3600U, 1U);
    length = append_text(out, capacity, length, ":");
    length = append_number(out, capacity, length, (seconds / 60U) % 60U, 2U);
    length = append_text(out, capacity, length, ":");
    return append_number(out, capacity, length, seconds % 60U, 2U);
}

static void draw_switch(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint8_t on)
{
    uint32_t knob = STARSTRUCK_SETTINGS_SWITCH_HEIGHT - 4U;
    starstruck_renderer2d_round_rect(renderer, x, y,
        STARSTRUCK_SETTINGS_SWITCH_WIDTH, STARSTRUCK_SETTINGS_SWITCH_HEIGHT,
        STARSTRUCK_SETTINGS_SWITCH_HEIGHT / 2U,
        on != 0U ? SETTINGS_SWITCH_ON : SETTINGS_SWITCH_OFF, 255U);
    /* Glass gloss on the upper half, like the taskbar icons. */
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1,
        STARSTRUCK_SETTINGS_SWITCH_WIDTH - 2U, STARSTRUCK_SETTINGS_SWITCH_HEIGHT / 2U,
        STARSTRUCK_SETTINGS_SWITCH_HEIGHT / 4U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_round_rect(renderer,
        on != 0U ? x + (int32_t)(STARSTRUCK_SETTINGS_SWITCH_WIDTH - knob) - 2 : x + 2,
        y + 2, knob, knob, knob / 2U, 0xFFFFFFU, 255U);
}

/* Where the switch of privacy row `row` sits, relative to the body. */
static void switch_origin(uint32_t width, uint32_t row, int32_t *x, int32_t *y)
{
    *x = (int32_t)width - 12 - (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH;
    /* Row 0 is the fixed telemetry line; switches start on row 1. */
    *y = STARSTRUCK_SETTINGS_ROW_Y + (int32_t)(row + 1U) * STARSTRUCK_SETTINGS_ROW_STEP + 4;
}

static void draw_heading(struct starstruck_renderer2d *renderer,
                         int32_t x, int32_t y, const char *title, const char *line)
{
    starstruck_renderer2d_text(renderer, x, y + 8, title, SETTINGS_INK, 2U);
    if (line != 0)
        starstruck_renderer2d_text(renderer, x, y + 30, line, SETTINGS_ACCENT, 1U);
}

static void draw_fact(struct starstruck_renderer2d *renderer,
                      int32_t x, int32_t y, const char *label, const char *value)
{
    starstruck_renderer2d_text(renderer, x, y, label, SETTINGS_MUTED, 1U);
    starstruck_renderer2d_text(renderer, x + 72, y, value, SETTINGS_INK, 1U);
}

static void draw_system(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint32_t width,
                        const struct starstruck_settings_info *info)
{
    char text[64];
    uint32_t length, bar_width;
    int32_t row = y + STARSTRUCK_SETTINGS_ROW_Y;

    draw_heading(renderer, x, y, "System", "Nothing about this PC is sent anywhere.");
    draw_fact(renderer, x, row + 4, "Name", "StarstruckOS");
    draw_fact(renderer, x, row + 22, "Version", "Developer preview");

    length = 0U;
    text[0] = '\0';
    if (info != 0) {
        length = starstruck_settings_format_mib(info->memory_used_kib, text, sizeof(text));
        length = append_text(text, sizeof(text), length, " of ");
        length += starstruck_settings_format_mib(info->memory_total_kib,
            text + length, (uint32_t)sizeof(text) - length);
        (void)append_text(text, sizeof(text), length, " in use");
    }
    draw_fact(renderer, x, row + 44, "Memory", text);
    /* A thin glass bar showing how much memory is in use. */
    bar_width = width > 92U ? width - 92U : 0U;
    starstruck_renderer2d_round_rect(renderer, x + 72, row + 56,
        bar_width, 8U, 4U, SETTINGS_TRACK, 255U);
    if (info != 0 && info->memory_total_kib != 0U && bar_width != 0U) {
        uint64_t used = info->memory_used_kib > info->memory_total_kib ?
            info->memory_total_kib : info->memory_used_kib;
        uint32_t filled = (uint32_t)((used * bar_width) / info->memory_total_kib);
        if (filled < 8U && used != 0U)
            filled = 8U;
        if (filled != 0U)
            starstruck_renderer2d_round_rect(renderer, x + 72, row + 56,
                filled, 8U, 4U, SETTINGS_SWITCH_ON, 255U);
    }

    length = 0U;
    text[0] = '\0';
    if (info != 0) {
        length = append_number(text, sizeof(text), 0U, info->screen_width, 1U);
        length = append_text(text, sizeof(text), length, " x ");
        (void)append_number(text, sizeof(text), length, info->screen_height, 1U);
    }
    draw_fact(renderer, x, row + 78, "Screen", text);

    text[0] = '\0';
    if (info != 0)
        (void)starstruck_settings_format_uptime(info->uptime_seconds, text, sizeof(text));
    draw_fact(renderer, x, row + 96, "Up for", text);
}

static void draw_privacy(struct starstruck_renderer2d *renderer,
                         int32_t x, int32_t y, uint32_t width,
                         const struct starstruck_settings_state *state)
{
    uint32_t i;
    int32_t body_left = x - STARSTRUCK_SETTINGS_CONTENT_X;

    draw_heading(renderer, x, y, "Privacy",
        "Nothing leaves this PC unless you turn it on.");
    starstruck_renderer2d_text(renderer, x, y + STARSTRUCK_SETTINGS_ROW_Y + 6,
        "Telemetry", SETTINGS_INK, 1U);
    starstruck_renderer2d_text(renderer, x, y + STARSTRUCK_SETTINGS_ROW_Y + 18,
        "None. StarstruckOS does not have any.", SETTINGS_MUTED, 1U);

    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i) {
        int32_t sx, sy;
        char note[64];
        uint32_t length;
        switch_origin(width, i, &sx, &sy);
        /* A faint divider above each row, from the text to the switch. */
        starstruck_renderer2d_blend(renderer, x, y + sy - 8,
            (uint32_t)(sx - STARSTRUCK_SETTINGS_CONTENT_X) +
                STARSTRUCK_SETTINGS_SWITCH_WIDTH, 1U, 0x9FC3DCU, 110U);
        starstruck_renderer2d_text(renderer, x, y + sy + 2,
            privacy_names[i], SETTINGS_INK, 1U);
        length = append_text(note, sizeof(note), 0U, privacy_notes[i]);
        if (i == STARSTRUCK_SETTINGS_DIAGNOSTIC_HISTORY_LOCAL) {
            length = append_number(note, sizeof(note), length,
                state->diagnostic_history_days, 1U);
            (void)append_text(note, sizeof(note), length, " days");
        }
        starstruck_renderer2d_text(renderer, x, y + sy + 14, note, SETTINGS_MUTED, 1U);
        draw_switch(renderer, body_left + sx, y + sy, state->privacy[i]);
    }
}

/* Rows on the Time and language page, relative to the body's top. */
static int32_t time_row_y(uint32_t row)
{
    return STARSTRUCK_SETTINGS_ROW_Y + (int32_t)row * STARSTRUCK_SETTINGS_ROW_STEP + 4;
}

/* The zone's back and forward buttons sit where a switch would. */
#define TIME_BUTTON_WIDTH 20U
static int32_t time_button_x(uint32_t width, uint32_t which)
{
    int32_t next_x = (int32_t)width - 12 - (int32_t)TIME_BUTTON_WIDTH;
    return which == 0U ? next_x - 4 - (int32_t)TIME_BUTTON_WIDTH : next_x;
}

static void draw_time_button(struct starstruck_renderer2d *renderer,
                             int32_t x, int32_t y, int forward)
{
    int32_t i;
    starstruck_renderer2d_round_rect(renderer, x, y, TIME_BUTTON_WIDTH,
        STARSTRUCK_SETTINGS_SWITCH_HEIGHT, 6U, 0xFFFFFFU, 235U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, TIME_BUTTON_WIDTH - 2U,
        STARSTRUCK_SETTINGS_SWITCH_HEIGHT / 2U, 4U, 0xFFFFFFU, 90U);
    /* A small solid arrow, drawn as narrowing rows so no glyph is needed. */
    for (i = 0; i < 4; ++i) {
        int32_t h = 7 - 2 * i;
        int32_t ax = forward ? x + 8 + i : x + 11 - i;
        starstruck_renderer2d_fill(renderer, ax, y + 4 + i, 1U, (uint32_t)h,
            SETTINGS_ACCENT);
    }
}

static void draw_time_row(struct starstruck_renderer2d *renderer,
                          int32_t x, int32_t y, uint32_t row, uint32_t max_width,
                          uint32_t divider_width,
                          const char *name, const char *note, uint32_t note_rgb)
{
    int32_t ry = y + time_row_y(row);
    /* A faint divider above each row after the first, as on Privacy. */
    if (row != 0U)
        starstruck_renderer2d_blend(renderer, x, ry - 8, divider_width, 1U,
            0x9FC3DCU, 110U);
    starstruck_renderer2d_text(renderer, x, ry + 2, name, SETTINGS_INK, 1U);
    starstruck_renderer2d_text_fit(renderer, x, ry + 14, note, note_rgb, 1U, max_width);
}

static void draw_time(struct starstruck_renderer2d *renderer,
                      int32_t x, int32_t y, uint32_t width,
                      const struct starstruck_settings_state *state)
{
    int32_t body_left = x - STARSTRUCK_SETTINGS_CONTENT_X;
    int32_t switch_x, switch_y;
    uint32_t control_room = (uint32_t)(time_button_x(width, 0U) -
        STARSTRUCK_SETTINGS_CONTENT_X) - 8U;
    uint32_t full_room = width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U;

    draw_heading(renderer, x, y, "Time and language",
        "The clock stays on this PC unless you say otherwise.");

    draw_time_row(renderer, x, y, 0U, control_room, full_room, "Time zone",
        starstruck_settings_time_zone_name(state->time_zone), SETTINGS_ACCENT);
    draw_time_button(renderer, body_left + time_button_x(width, 0U),
        y + time_row_y(0U), 0);
    draw_time_button(renderer, body_left + time_button_x(width, 1U),
        y + time_row_y(0U), 1);

    switch_origin(width, 0U, &switch_x, &switch_y);
    draw_time_row(renderer, x, y, 1U, control_room, full_room,
        "Set the clock from the internet",
        "Asks a time server. The same switch as on Privacy.", SETTINGS_MUTED);
    draw_switch(renderer, body_left + switch_x, y + time_row_y(1U),
        state->privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC]);

    draw_time_row(renderer, x, y, 2U, full_room, full_room, "Keyboard layout",
        "English (US). More layouts come with the keyboard driver.", SETTINGS_MUTED);
    draw_time_row(renderer, x, y, 3U, full_room, full_room, "Date and time",
        "Shown once StarstruckOS reads the PC's clock.", SETTINGS_MUTED);
}

/*
 * Accounts: one local account, never an online one. Sign-in, passwords
 * and recovery codes come with user accounts (ROADMAP P3), so the page
 * says plainly what works today.
 */
static void draw_accounts(struct starstruck_renderer2d *renderer,
                          int32_t x, int32_t y, uint32_t width,
                          const struct starstruck_settings_state *state)
{
    int32_t body_left = x - STARSTRUCK_SETTINGS_CONTENT_X;
    int32_t switch_x, switch_y;
    uint32_t full_room = width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U;
    uint32_t control_room;
    const char *name;
    char initial[2];

    switch_origin(width, 0U, &switch_x, &switch_y);
    control_room = (uint32_t)(switch_x - STARSTRUCK_SETTINGS_CONTENT_X) - 8U;
    draw_heading(renderer, x, y, "Accounts",
        "Your account lives on this PC. No online account needed.");

    /* Row 0: the same round badge and name as the start menu: from
     * first-boot setup or the saved name, else "User" (no preset account). */
    name = starstruck_renderer2d_account_label();
    initial[0] = name[0];
    if (initial[0] >= 'a' && initial[0] <= 'z')
        initial[0] = (char)(initial[0] - 'a' + 'A');
    initial[1] = '\0';
    starstruck_renderer2d_round_rect(renderer, body_left + (int32_t)width - 12 - 28,
        y + time_row_y(0U) - 2, 28U, 28U, 14U, SETTINGS_ACCENT, 255U);
    starstruck_renderer2d_round_rect(renderer, body_left + (int32_t)width - 12 - 27,
        y + time_row_y(0U) - 1, 26U, 13U, 7U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_text(renderer,
        body_left + (int32_t)width - 12 - 14 -
            (int32_t)(starstruck_renderer2d_text_width(initial, 1U) / 2U),
        y + time_row_y(0U) + 8, initial, 0xFFFFFFU, 1U);
    draw_time_row(renderer, x, y, 0U, control_room, full_room,
        name,
        "Local account on this PC. Owner.", SETTINGS_ACCENT);

    draw_time_row(renderer, x, y, 1U, control_room, full_room,
        "Ask for a password at sign-in",
        "Used once the sign-in screen exists.", SETTINGS_MUTED);
    draw_switch(renderer, body_left + switch_x, y + time_row_y(1U),
        state->password_required);

    draw_time_row(renderer, x, y, 2U, full_room, full_room, "Recovery code",
        "None yet. You can make one once sign-in exists.", SETTINGS_MUTED);
    draw_time_row(renderer, x, y, 3U, full_room, full_room, "Computer name",
        "starstruck. Never built from your name.", SETTINGS_MUTED);
}

/* Personalization: glass level, accent colour and wallpaper. */
static void draw_personalization(struct starstruck_renderer2d *renderer,
                                 int32_t x, int32_t y, uint32_t width,
                                 const struct starstruck_settings_state *state)
{
    int32_t body_left = x - STARSTRUCK_SETTINGS_CONTENT_X;
    uint32_t control_room = (uint32_t)(time_button_x(width, 0U) -
        STARSTRUCK_SETTINGS_CONTENT_X) - 8U;
    uint32_t full_room = width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U;
    uint32_t row;

    draw_heading(renderer, x, y, "Personalization",
        "Make the desktop yours. Nothing here costs extra memory.");

    draw_time_row(renderer, x, y, 0U, control_room, full_room, "Glass",
        starstruck_settings_glass_name(state->glass), SETTINGS_ACCENT);
    draw_time_row(renderer, x, y, 1U, control_room, full_room, "Accent colour",
        starstruck_settings_accent_name(state->accent), SETTINGS_ACCENT);
    for (row = 0U; row < 2U; ++row) {
        draw_time_button(renderer, body_left + time_button_x(width, 0U),
            y + time_row_y(row), 0);
        draw_time_button(renderer, body_left + time_button_x(width, 1U),
            y + time_row_y(row), 1);
    }
    /* A swatch of the accent beside its name. */
    starstruck_renderer2d_round_rect(renderer,
        x + (int32_t)starstruck_renderer2d_text_width(
            starstruck_settings_accent_name(state->accent), 1U) + 8,
        y + time_row_y(1U) + 13, 22U, 11U, 5U, SETTINGS_ACCENT, 255U);

    draw_time_row(renderer, x, y, 2U, full_room, full_room, "Wallpaper",
        "Night aurora (built in). Your own pictures come later.", SETTINGS_MUTED);
    draw_time_row(renderer, x, y, 3U, full_room, full_room, "Where it shows",
        "Settings uses the accent now. Glass applies in a later update.",
        SETTINGS_MUTED);
}

/* About: what this system is, with Fyxa sitting on the right. */
static void draw_about(struct starstruck_renderer2d *renderer,
                       int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    const struct starstruck_sprite *fyxa = &starstruck_mascot_about;
    const uint32_t reflect_rows = 28U;
    int32_t row = y + STARSTRUCK_SETTINGS_ROW_Y;

    draw_heading(renderer, x, y, "About", "Made to be fast, light and private.");
    draw_fact(renderer, x, row + 4, "Name", "StarstruckOS");
    draw_fact(renderer, x, row + 22, "Version", "Developer preview");
    draw_fact(renderer, x, row + 40, "Mascot", "Fyxa");
    starstruck_renderer2d_text(renderer, x, row + 66,
        "Fyxa is our robot bunny and your", SETTINGS_INK, 1U);
    starstruck_renderer2d_text(renderer, x, row + 78,
        "optional helper. She only works on", SETTINGS_INK, 1U);
    starstruck_renderer2d_text(renderer, x, row + 90,
        "this PC and never sends your data.", SETTINGS_INK, 1U);
    starstruck_renderer2d_text(renderer, x, row + 112,
        "No telemetry. No ads.", SETTINGS_MUTED, 1U);
    starstruck_renderer2d_text(renderer, x, row + 124,
        "No account needed.", SETTINGS_MUTED, 1U);
    /* Fyxa lies on the glass floor at the bottom right, if there is room
     * beside the text: a soft contact shadow where she touches it, and her
     * reflection starting on the very next row. */
    if (width >= 200U + fyxa->width &&
        height >= 20U + fyxa->height + reflect_rows) {
        int32_t fx = x + (int32_t)width - (int32_t)fyxa->width - 6;
        int32_t fy = y + (int32_t)height - (int32_t)fyxa->height -
            (int32_t)reflect_rows - 4;
        (void)starstruck_sprite_draw_on_floor(renderer, fyxa, fx, fy,
            reflect_rows, 150U);
    }
}

void starstruck_settings_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_settings_state *state,
    const struct starstruck_settings_info *info)
{
    uint32_t i;
    int32_t content_x = x + STARSTRUCK_SETTINGS_CONTENT_X;
    uint32_t content_width;

    if (renderer == 0 || state == 0 ||
        width < STARSTRUCK_SETTINGS_MIN_WIDTH || height < STARSTRUCK_SETTINGS_MIN_HEIGHT)
        return;
    settings_accent = starstruck_settings_accent_rgb(state->accent);
    content_width = width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U;

    /* Left: the page list on a soft blue pane, as in Explorer. */
    starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_SETTINGS_SIDEBAR_X,
        y + 8, STARSTRUCK_SETTINGS_SIDEBAR_WIDTH, height - 16U, 6U, SETTINGS_PANE, 220U);
    starstruck_renderer2d_text(renderer, x + 18, y + 16, "Settings", SETTINGS_ACCENT, 1U);
    for (i = 0U; i < STARSTRUCK_SETTINGS_PAGE_COUNT; ++i) {
        int32_t row_y = y + STARSTRUCK_SETTINGS_NAV_Y + (int32_t)i * STARSTRUCK_SETTINGS_NAV_STEP;
        if ((uint32_t)(row_y - y) + STARSTRUCK_SETTINGS_NAV_HEIGHT > height)
            break;
        if (i == state->page) {
            starstruck_renderer2d_round_rect(renderer, x + 12, row_y,
                STARSTRUCK_SETTINGS_SIDEBAR_WIDTH - 8U, STARSTRUCK_SETTINGS_NAV_HEIGHT,
                6U, 0xFFFFFFU, 235U);
            starstruck_renderer2d_round_rect(renderer, x + 14, row_y + 5,
                3U, STARSTRUCK_SETTINGS_NAV_HEIGHT - 10U, 1U, SETTINGS_ACCENT, 255U);
        }
        starstruck_renderer2d_text(renderer, x + 24, row_y + 6, page_names[i],
            i == state->page ? SETTINGS_INK : 0x3E6683U, 1U);
    }

    switch (state->page) {
    case STARSTRUCK_SETTINGS_PAGE_SYSTEM:
        draw_system(renderer, content_x, y, content_width, info);
        break;
    case STARSTRUCK_SETTINGS_PAGE_PRIVACY:
        draw_privacy(renderer, content_x, y, width, state);
        break;
    case STARSTRUCK_SETTINGS_PAGE_ABOUT:
        draw_about(renderer, content_x, y, content_width, height);
        break;
    case STARSTRUCK_SETTINGS_PAGE_TIME:
        draw_time(renderer, content_x, y, width, state);
        break;
    case STARSTRUCK_SETTINGS_PAGE_ACCOUNTS:
        draw_accounts(renderer, content_x, y, width, state);
        break;
    case STARSTRUCK_SETTINGS_PAGE_PERSONALIZATION:
        draw_personalization(renderer, content_x, y, width, state);
        break;
    case STARSTRUCK_SETTINGS_PAGE_SOUND:
    case STARSTRUCK_SETTINGS_PAGE_UPDATES:
    case STARSTRUCK_SETTINGS_PAGE_SECURITY:
        /* The kernel draws sound_page.c, updates_page.c or security_page.c
         * here, with its backend; those pages say themselves what is not
         * connected or saved. */
        return;
    case STARSTRUCK_SETTINGS_PAGE_PROTECTION:
        /* The kernel draws protection_page.c under this heading. */
        draw_heading(renderer, content_x, y, page_names[state->page], 0);
        return;
    default:
        if (state->page < STARSTRUCK_SETTINGS_PAGE_COUNT) {
            draw_heading(renderer, content_x, y, page_names[state->page], 0);
            starstruck_renderer2d_text(renderer, content_x, y + STARSTRUCK_SETTINGS_ROW_Y + 6,
                "This page is on the way. It will hold", SETTINGS_INK, 1U);
            starstruck_renderer2d_text(renderer, content_x, y + STARSTRUCK_SETTINGS_ROW_Y + 20,
                page_plans[state->page], SETTINGS_MUTED, 1U);
            /* Fyxa keeps her own page company until it is built: her top
             * half only (Script's pick), peeking up from the window's
             * bottom edge below the text, so she needs no floor. */
            if (state->page == STARSTRUCK_SETTINGS_PAGE_FYXA &&
                content_width >= 16U + starstruck_mascot_standing.width &&
                height >= STARSTRUCK_SETTINGS_ROW_Y + 50U + starstruck_mascot_standing.height) {
                const struct starstruck_sprite *fyxa = &starstruck_mascot_standing;
                int32_t fx = content_x + (int32_t)content_width - (int32_t)fyxa->width - 16;
                int32_t fy = y + (int32_t)height - (int32_t)fyxa->height;
                (void)starstruck_sprite_draw(renderer, fyxa, fx, fy);
            }
        }
        break;
    }

    if (state->changed != 0U && starstruck_settings_unsaved_note(info) != 0)
        starstruck_renderer2d_text(renderer, content_x, y + (int32_t)height - 20,
            starstruck_settings_unsaved_note(info), SETTINGS_MUTED, 1U);
}

const char *starstruck_settings_unsaved_note(const struct starstruck_settings_info *info)
{
    if (info != 0 && info->live_mode != 0U)
        return "Live mode: changes are gone at shut down.";
    if (info == 0 || info->keeps_after_restart == 0U)
        return "Lost at restart: no disk to save on.";
    return 0;
}

int starstruck_settings_show_page(struct starstruck_settings_state *state,
                                  uint32_t page)
{
    if (state == 0 || page >= STARSTRUCK_SETTINGS_PAGE_COUNT)
        return 0;
    state->page = (uint8_t)page;
    return 1;
}

int starstruck_settings_click(
    struct starstruck_settings_state *state,
    uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    uint32_t i;

    if (state == 0 || width < STARSTRUCK_SETTINGS_MIN_WIDTH ||
        height < STARSTRUCK_SETTINGS_MIN_HEIGHT || x < 0 || y < 0 ||
        (uint32_t)x >= width || (uint32_t)y >= height)
        return 0;

    if (x >= STARSTRUCK_SETTINGS_SIDEBAR_X &&
        x < STARSTRUCK_SETTINGS_SIDEBAR_X + (int32_t)STARSTRUCK_SETTINGS_SIDEBAR_WIDTH &&
        y >= STARSTRUCK_SETTINGS_NAV_Y) {
        uint32_t row = (uint32_t)(y - STARSTRUCK_SETTINGS_NAV_Y) /
            (uint32_t)STARSTRUCK_SETTINGS_NAV_STEP;
        uint32_t inside = (uint32_t)(y - STARSTRUCK_SETTINGS_NAV_Y) %
            (uint32_t)STARSTRUCK_SETTINGS_NAV_STEP;
        if (row >= STARSTRUCK_SETTINGS_PAGE_COUNT || inside >= STARSTRUCK_SETTINGS_NAV_HEIGHT ||
            (uint32_t)(STARSTRUCK_SETTINGS_NAV_Y + (int32_t)row * STARSTRUCK_SETTINGS_NAV_STEP) +
                STARSTRUCK_SETTINGS_NAV_HEIGHT > height)
            return 0;
        if (state->page == row)
            return 0;
        state->page = (uint8_t)row;
        return 1;
    }

    if (state->page == STARSTRUCK_SETTINGS_PAGE_TIME) {
        int32_t row0 = time_row_y(0U), row1 = time_row_y(1U);
        int32_t switch_x, switch_y;
        uint32_t which;
        for (which = 0U; which < 2U; ++which) {
            int32_t bx = time_button_x(width, which);
            if (x >= bx - 2 && x < bx + (int32_t)TIME_BUTTON_WIDTH + 2 &&
                y >= row0 - 4 && y < row0 + (int32_t)STARSTRUCK_SETTINGS_SWITCH_HEIGHT + 4) {
                uint32_t count = STARSTRUCK_SETTINGS_TIME_ZONE_COUNT;
                state->time_zone = (uint8_t)(which == 0U ?
                    (state->time_zone + count - 1U) % count :
                    (state->time_zone + 1U) % count);
                state->changed = 1U;
                return 1;
            }
        }
        switch_origin(width, 0U, &switch_x, &switch_y);
        if (x >= switch_x - 4 &&
            x < switch_x + (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 4 &&
            y >= row1 - 4 && y < row1 + (int32_t)STARSTRUCK_SETTINGS_SWITCH_HEIGHT + 4 &&
            (uint32_t)row1 + STARSTRUCK_SETTINGS_SWITCH_HEIGHT <= height) {
            uint8_t *sync = &state->privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC];
            *sync = *sync != 0U ? 0U : 1U;
            state->changed = 1U;
            return 1;
        }
        return 0;
    }

    if (state->page == STARSTRUCK_SETTINGS_PAGE_PERSONALIZATION) {
        uint32_t row, which;
        for (row = 0U; row < 2U; ++row) {
            int32_t ry = time_row_y(row);
            for (which = 0U; which < 2U; ++which) {
                int32_t bx = time_button_x(width, which);
                if (x >= bx - 2 && x < bx + (int32_t)TIME_BUTTON_WIDTH + 2 &&
                    y >= ry - 4 && y < ry + (int32_t)STARSTRUCK_SETTINGS_SWITCH_HEIGHT + 4) {
                    uint32_t count = row == 0U ? STARSTRUCK_SETTINGS_GLASS_COUNT :
                        STARSTRUCK_SETTINGS_ACCENT_COUNT;
                    uint8_t *value = row == 0U ? &state->glass : &state->accent;
                    *value = (uint8_t)(which == 0U ? (*value + count - 1U) % count :
                        (*value + 1U) % count);
                    state->changed = 1U;
                    return 1;
                }
            }
        }
        return 0;
    }

    if (state->page == STARSTRUCK_SETTINGS_PAGE_ACCOUNTS) {
        int32_t row1 = time_row_y(1U);
        int32_t switch_x, switch_y;
        switch_origin(width, 0U, &switch_x, &switch_y);
        if (x >= switch_x - 4 &&
            x < switch_x + (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 4 &&
            y >= row1 - 4 && y < row1 + (int32_t)STARSTRUCK_SETTINGS_SWITCH_HEIGHT + 4 &&
            (uint32_t)row1 + STARSTRUCK_SETTINGS_SWITCH_HEIGHT <= height) {
            state->password_required = state->password_required != 0U ? 0U : 1U;
            state->changed = 1U;
            return 1;
        }
        return 0;
    }

    if (state->page != STARSTRUCK_SETTINGS_PAGE_PRIVACY)
        return 0;
    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i) {
        int32_t sx, sy;
        switch_origin(width, i, &sx, &sy);
        /* A few pixels of slack round the switch make it easy to hit. */
        if (x >= sx - 4 && x < sx + (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 4 &&
            y >= sy - 4 && y < sy + (int32_t)STARSTRUCK_SETTINGS_SWITCH_HEIGHT + 4 &&
            (uint32_t)sy + STARSTRUCK_SETTINGS_SWITCH_HEIGHT <= height) {
            state->privacy[i] = state->privacy[i] != 0U ? 0U : 1U;
            state->changed = 1U;
            return 1;
        }
    }
    return 0;
}
