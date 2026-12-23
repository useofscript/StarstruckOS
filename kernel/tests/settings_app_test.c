#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings_app.h"
#include "setup_defaults_conf.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The default window body: 520 x 290 window minus title bar and frame. */
#define BODY_X 60
#define BODY_Y 70
#define BODY_W 512U
#define BODY_H 258U

static struct starstruck_framebuffer_info screen_info(void)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, (uint64_t)SCREEN_W * SCREEN_H * 4ULL,
        SCREEN_W, SCREEN_H, SCREEN_W, STARSTRUCK_PIXEL_FORMAT_BGRX8,
        0U, 0U, 0U, 0U
    };
    return value;
}

static void test_defaults_match_first_boot(void)
{
    struct starstruck_settings_state state;
    uint32_t i;
    memset(&state, 0xA5, sizeof(state));
    starstruck_settings_init(&state);
    assert(state.page == STARSTRUCK_SETTINGS_PAGE_SYSTEM);
    /* No privacy setting starts on, the local diagnostic history included. */
    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i)
        assert(state.privacy[i] == 0U);
    /* And each switch matches setup-defaults.conf, the file the default
     * check reads, so the two can't drift apart again. */
    assert(state.privacy[STARSTRUCK_SETTINGS_CRASH_REPORT_UPLOAD] ==
           starstruck_setup_default("CRASH_REPORT_UPLOAD"));
    assert(state.privacy[STARSTRUCK_SETTINGS_LOCATION_SERVICES] ==
           starstruck_setup_default("LOCATION_SERVICES"));
    assert(state.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] ==
           starstruck_setup_default("NETWORK_TIME_SYNC"));
    assert(state.privacy[STARSTRUCK_SETTINGS_DIAGNOSTIC_HISTORY_LOCAL] ==
           starstruck_setup_default("DIAGNOSTIC_HISTORY_LOCAL"));
    assert(state.diagnostic_history_days ==
           starstruck_setup_default("DIAGNOSTIC_HISTORY_DAYS"));
    /* TIME_ZONE=UTC */
    assert(state.time_zone == STARSTRUCK_SETTINGS_TIME_ZONE_UTC);
    /* PASSWORD_REQUIRED=1 */
    assert(state.password_required == 1U);
    assert(state.password_required ==
           starstruck_setup_default("PASSWORD_REQUIRED"));
    assert(state.glass == STARSTRUCK_SETTINGS_GLASS_NORMAL && state.accent == 0U);
    assert(starstruck_settings_time_zone_offset(state.time_zone) == 0);
    assert(state.changed == 0U);
    /* The whole app fits the "under 4 KiB of state" rule with room to spare. */
    assert(sizeof(state) < 64U);
    starstruck_settings_init(0);
}

static void test_formatting(void)
{
    char text[32];
    assert(starstruck_settings_format_mib(0U, text, sizeof(text)) == 5U);
    assert(strcmp(text, "0 MiB") == 0);
    assert(starstruck_settings_format_mib(2097152U, text, sizeof(text)) == 8U);
    assert(strcmp(text, "2048 MiB") == 0);
    (void)starstruck_settings_format_mib(1048064U, text, sizeof(text));
    assert(strcmp(text, "1024 MiB") == 0); /* 1023.5 rounds up */
    (void)starstruck_settings_format_uptime(0U, text, sizeof(text));
    assert(strcmp(text, "0:00:00") == 0);
    (void)starstruck_settings_format_uptime(3U * 3600U + 7U * 60U + 42U, text, sizeof(text));
    assert(strcmp(text, "3:07:42") == 0);
    (void)starstruck_settings_format_uptime(100U * 3600U + 5U, text, sizeof(text));
    assert(strcmp(text, "100:00:05") == 0);
    /* Too small a buffer is cut short but always ends in a NUL. */
    assert(starstruck_settings_format_mib(2097152U, text, 4U) == 3U);
    assert(strcmp(text, "204") == 0);
    assert(starstruck_settings_format_mib(5U, text, 0U) == 0U);
    assert(starstruck_settings_format_uptime(5U, 0, 8U) == 0U);
    assert(strcmp(starstruck_settings_page_name(STARSTRUCK_SETTINGS_PAGE_PRIVACY), "Privacy") == 0);
    assert(strcmp(starstruck_settings_page_name(99U), "") == 0);
}

static int32_t nav_y(uint32_t page)
{
    return STARSTRUCK_SETTINGS_NAV_Y + (int32_t)page * STARSTRUCK_SETTINGS_NAV_STEP + 10;
}

static void test_page_clicks(void)
{
    struct starstruck_settings_state state;
    uint32_t page;
    starstruck_settings_init(&state);
    for (page = 0U; page < STARSTRUCK_SETTINGS_PAGE_COUNT; ++page) {
        int expected = page != state.page;
        assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40, nav_y(page)) == expected);
        assert(state.page == page);
        /* A second click on the chosen page changes nothing. */
        assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40, nav_y(page)) == 0);
    }
    /* The gap between rows, above the list, and outside the body do nothing. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40,
        STARSTRUCK_SETTINGS_NAV_Y + (int32_t)STARSTRUCK_SETTINGS_NAV_HEIGHT) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40, 10) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, -1, nav_y(0)) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40, (int32_t)BODY_H) == 0);
    assert(starstruck_settings_click(&state, 100U, BODY_H, 40, nav_y(0)) == 0);
    assert(starstruck_settings_click(0, BODY_W, BODY_H, 40, nav_y(0)) == 0);
    assert(state.page == STARSTRUCK_SETTINGS_PAGE_COUNT - 1U);
    assert(state.changed == 0U);
}

static void test_privacy_switches(void)
{
    struct starstruck_settings_state state;
    uint32_t i;
    int32_t switch_x = (int32_t)BODY_W - 12 - (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 10;
    starstruck_settings_init(&state);

    /* Switches only answer on the Privacy page. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, switch_x,
        STARSTRUCK_SETTINGS_ROW_Y + STARSTRUCK_SETTINGS_ROW_STEP + 10) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40,
        nav_y(STARSTRUCK_SETTINGS_PAGE_PRIVACY)) == 1);
    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i) {
        int32_t y = STARSTRUCK_SETTINGS_ROW_Y +
            (int32_t)(i + 1U) * STARSTRUCK_SETTINGS_ROW_STEP + 4 + 8;
        uint8_t before = state.privacy[i];
        assert(starstruck_settings_click(&state, BODY_W, BODY_H, switch_x, y) == 1);
        assert(state.privacy[i] == (before != 0U ? 0U : 1U));
        assert(state.changed == 1U);
        assert(starstruck_settings_click(&state, BODY_W, BODY_H, switch_x, y) == 1);
        assert(state.privacy[i] == before);
    }
    /* The telemetry row has no switch, and the label text is not a switch. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, switch_x,
        STARSTRUCK_SETTINGS_ROW_Y + 10) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 200,
        STARSTRUCK_SETTINGS_ROW_Y + STARSTRUCK_SETTINGS_ROW_STEP + 12) == 0);
}

static void test_time_page(void)
{
    struct starstruck_settings_state state;
    uint32_t zone;
    int32_t next_x = (int32_t)BODY_W - 12 - 20 + 8;
    int32_t back_x = next_x - 24;
    int32_t zone_y = STARSTRUCK_SETTINGS_ROW_Y + 4 + 8;
    int32_t sync_x = (int32_t)BODY_W - 12 - (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 10;
    int32_t sync_y = STARSTRUCK_SETTINGS_ROW_Y + STARSTRUCK_SETTINGS_ROW_STEP + 4 + 8;

    /* The zone list runs west to east, every name says its own offset. */
    for (zone = 0U; zone < STARSTRUCK_SETTINGS_TIME_ZONE_COUNT; ++zone) {
        const char *name = starstruck_settings_time_zone_name(zone);
        int32_t minutes = starstruck_settings_time_zone_offset(zone);
        int32_t shown = (name[4] - '0') * 600 + (name[5] - '0') * 60 +
            (name[7] - '0') * 10 + (name[8] - '0');
        assert(strncmp(name, "UTC", 3) == 0 && name[9] == ' ');
        assert(minutes == (name[3] == '-' ? -shown : shown));
        if (zone != 0U)
            assert(minutes > starstruck_settings_time_zone_offset(zone - 1U));
    }
    assert(starstruck_settings_time_zone_name(STARSTRUCK_SETTINGS_TIME_ZONE_COUNT)[0] == '\0');
    assert(starstruck_settings_time_zone_offset(4U) == -300);

    starstruck_settings_init(&state);
    /* The buttons only answer on their own page. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, zone_y) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40,
        nav_y(STARSTRUCK_SETTINGS_PAGE_TIME)) == 1);
    assert(state.page == STARSTRUCK_SETTINGS_PAGE_TIME);

    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, zone_y) == 1);
    assert(state.time_zone == STARSTRUCK_SETTINGS_TIME_ZONE_UTC + 1U);
    assert(state.changed == 1U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, back_x, zone_y) == 1);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, back_x, zone_y) == 1);
    assert(state.time_zone == STARSTRUCK_SETTINGS_TIME_ZONE_UTC - 1U);
    /* Both ends wrap round. */
    state.time_zone = 0U;
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, back_x, zone_y) == 1);
    assert(state.time_zone == STARSTRUCK_SETTINGS_TIME_ZONE_COUNT - 1U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, zone_y) == 1);
    assert(state.time_zone == 0U);

    /* Network time is the Privacy page's switch, not a second copy. */
    assert(state.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] == 0U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, sync_x, sync_y) == 1);
    assert(state.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] == 1U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, sync_x, sync_y) == 1);
    assert(state.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] == 0U);

    /* Text and empty rows are not buttons. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 200, zone_y) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x,
        STARSTRUCK_SETTINGS_ROW_Y + 2 * STARSTRUCK_SETTINGS_ROW_STEP + 12) == 0);
}

static void test_accounts_page(void)
{
    struct starstruck_settings_state state;
    int32_t sync_x = (int32_t)BODY_W - 12 - (int32_t)STARSTRUCK_SETTINGS_SWITCH_WIDTH + 10;
    int32_t row1_y = STARSTRUCK_SETTINGS_ROW_Y + STARSTRUCK_SETTINGS_ROW_STEP + 4 + 8;
    starstruck_settings_init(&state);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40,
        nav_y(STARSTRUCK_SETTINGS_PAGE_ACCOUNTS)) == 1);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, sync_x, row1_y) == 1);
    assert(state.password_required == 0U && state.changed == 1U);
    /* The password switch is its own setting, not network time. */
    assert(state.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] == 0U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, sync_x, row1_y) == 1);
    assert(state.password_required == 1U);
    /* The name row and the rows below have nothing to press. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 200, row1_y) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, sync_x,
        STARSTRUCK_SETTINGS_ROW_Y + 2 * STARSTRUCK_SETTINGS_ROW_STEP + 12) == 0);
}

static void test_personalization_page(void)
{
    struct starstruck_settings_state state;
    uint32_t i;
    int32_t next_x = (int32_t)BODY_W - 12 - 20 + 8;
    int32_t back_x = next_x - 24;
    int32_t glass_y = STARSTRUCK_SETTINGS_ROW_Y + 4 + 8;
    int32_t accent_y = glass_y + STARSTRUCK_SETTINGS_ROW_STEP;

    /* Every choice has a name; the default accent is the old sky blue. */
    for (i = 0U; i < STARSTRUCK_SETTINGS_GLASS_COUNT; ++i)
        assert(starstruck_settings_glass_name(i)[0] != '\0');
    for (i = 0U; i < STARSTRUCK_SETTINGS_ACCENT_COUNT; ++i)
        assert(starstruck_settings_accent_name(i)[0] != '\0');
    assert(starstruck_settings_accent_rgb(0U) == 0x2F7FC8U);
    assert(starstruck_settings_accent_rgb(99U) == 0x2F7FC8U);
    assert(starstruck_settings_glass_name(99U)[0] == '\0');

    starstruck_settings_init(&state);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, accent_y) == 0);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, 40,
        nav_y(STARSTRUCK_SETTINGS_PAGE_PERSONALIZATION)) == 1);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, glass_y) == 1);
    assert(state.glass == STARSTRUCK_SETTINGS_GLASS_LOW_POWER && state.changed == 1U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, glass_y) == 1);
    assert(state.glass == STARSTRUCK_SETTINGS_GLASS_NORMAL);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, back_x, accent_y) == 1);
    assert(state.accent == STARSTRUCK_SETTINGS_ACCENT_COUNT - 1U);
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x, accent_y) == 1);
    assert(state.accent == 0U);
    assert(state.glass == STARSTRUCK_SETTINGS_GLASS_NORMAL);
    /* The wallpaper row has nothing to press. */
    assert(starstruck_settings_click(&state, BODY_W, BODY_H, next_x,
        accent_y + STARSTRUCK_SETTINGS_ROW_STEP) == 0);
}

static void test_unsaved_note(void)
{
    struct starstruck_settings_info facts = {
        2097152U, 9728U, SCREEN_W, SCREEN_H, 3725U, 0U, 0U
    };
    assert(strcmp(starstruck_settings_unsaved_note(0),
                  "Lost at restart: no disk to save on.") == 0);
    assert(strcmp(starstruck_settings_unsaved_note(&facts),
                  "Lost at restart: no disk to save on.") == 0);
    facts.keeps_after_restart = 1U;
    assert(starstruck_settings_unsaved_note(&facts) == 0);
    facts.keeps_after_restart = 0U;
    facts.live_mode = 1U;
    assert(strcmp(starstruck_settings_unsaved_note(&facts),
                  "Live mode: changes are gone at shut down.") == 0);
}

static void test_draw_stays_in_body(void)
{
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    struct starstruck_settings_state state;
    struct starstruck_settings_info facts = {
        2097152U, 9728U, SCREEN_W, SCREEN_H, 3725U, 0U, 0U
    };
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    uint32_t page, x, y;
    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    starstruck_settings_init(&state);
    state.changed = 1U;
    for (page = 0U; page < STARSTRUCK_SETTINGS_PAGE_COUNT; ++page) {
        uint32_t drawn = 0U;
        memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
        state.page = (uint8_t)page;
        starstruck_settings_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &state,
            page == 0U ? &facts : 0);
        for (y = 0U; y < SCREEN_H; ++y)
            for (x = 0U; x < SCREEN_W; ++x) {
                int inside = x >= (uint32_t)BODY_X && x < BODY_X + BODY_W &&
                    y >= (uint32_t)BODY_Y && y < BODY_Y + BODY_H;
                if (pixels[y * SCREEN_W + x] != 0U) {
                    assert(inside);
                    ++drawn;
                }
            }
        assert(drawn > 1000U);
    }
    /* A body that is too small, or no state, draws nothing at all. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_settings_draw(&renderer, BODY_X, BODY_Y, 200U, 100U, &state, &facts);
    starstruck_settings_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, 0, &facts);
    starstruck_settings_draw(0, BODY_X, BODY_Y, BODY_W, BODY_H, &state, &facts);
    for (x = 0U; x < SCREEN_W * SCREEN_H; ++x)
        assert(pixels[x] == 0U);
    free(pixels);
}

int main(void)
{
    test_defaults_match_first_boot();
    test_formatting();
    test_page_clicks();
    test_privacy_switches();
    test_time_page();
    test_accounts_page();
    test_personalization_page();
    test_unsaved_note();
    test_draw_stays_in_body();
    puts("x86-64 Settings app tests passed");
    return 0;
}
