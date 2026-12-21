#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "setup_screen.h"
#include "settings_app.h"
#include "setup_defaults_conf.h"

#define W 640U
#define H 400U

static struct starstruck_setup_layout layout_for(uint32_t width, uint32_t height)
{
    struct starstruck_setup_layout layout;
    assert(starstruck_setup_layout(width, height, &layout));
    return layout;
}

static int click_rect(struct starstruck_setup_state *s,
                      const struct starstruck_setup_rect *r)
{
    return starstruck_setup_click(s, W, H, r->x + (int32_t)r->width / 2,
        r->y + (int32_t)r->height / 2);
}

static void type(struct starstruck_setup_state *s, const char *text)
{
    while (*text != '\0')
        (void)starstruck_setup_key(s, (uint8_t)*text++, 0x10U, 0U, 0U);
}

static void key_tab(struct starstruck_setup_state *s)
{
    assert(starstruck_setup_key(s, '\t', 0x0FU, 0U, 0U));
}

static void key_enter(struct starstruck_setup_state *s)
{
    (void)starstruck_setup_key(s, '\n', 0x1CU, 0U, 0U);
}

static void draw_at(struct starstruck_setup_state *s, uint32_t width, uint32_t height)
{
    struct starstruck_framebuffer_info info = {
        0xE0000000ULL, (uint64_t)width * height * 4ULL,
        width, height, width, STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U
    };
    struct starstruck_renderer2d renderer;
    uint64_t mapped = (info.byte_size + 4095U) & ~(uint64_t)4095U;
    uint32_t *pixels = calloc((size_t)mapped, 1U);
    assert(pixels != NULL);
    assert(starstruck_renderer2d_init(&renderer, pixels, mapped, &info));
    starstruck_setup_draw(&renderer, s);
    free(pixels);
}

static int all_zero(const char *bytes, size_t length)
{
    size_t i;
    for (i = 0U; i < length; ++i)
        if (bytes[i] != 0)
            return 0;
    return 1;
}

static void test_defaults_match_the_conf_file(void)
{
    struct starstruck_setup_state s;
    starstruck_setup_init(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_WELCOME);
    assert(!starstruck_setup_finished(&s));
    assert(s.choices.network_time_sync == starstruck_setup_default("NETWORK_TIME_SYNC"));
    assert(s.choices.location_services == starstruck_setup_default("LOCATION_SERVICES"));
    assert(s.choices.diagnostic_history == starstruck_setup_default("DIAGNOSTIC_HISTORY_LOCAL"));
    assert(s.choices.fyxa_enabled == starstruck_setup_default("FYXA_ENABLED"));
    assert(s.choices.update_check == starstruck_setup_default("UPDATE_CHECK"));
    assert(s.choices.update_auto_install == starstruck_setup_default("UPDATE_AUTO_INSTALL"));
    assert(s.choices.update_recovery_point == starstruck_setup_default("UPDATE_RECOVERY_POINT"));
    /* No privacy choice starts on. */
    assert(s.choices.network_time_sync == 0U && s.choices.location_services == 0U &&
           s.choices.diagnostic_history == 0U && s.choices.fyxa_enabled == 0U);
    /* No preset account. */
    assert(s.display_length == 0U && s.user_length == 0U && s.password_set == 0U);
    assert(s.choices.time_zone == STARSTRUCK_SETTINGS_TIME_ZONE_UTC);
    assert(strncmp(starstruck_setup_time_zone_name(s.choices.time_zone), "UTC+00:00", 9) == 0);
}

static void test_layout(void)
{
    struct starstruck_setup_layout l;
    uint32_t i;
    assert(!starstruck_setup_layout(479U, 400U, &l));
    assert(!starstruck_setup_layout(640U, 359U, &l));
    assert(!starstruck_setup_layout(640U, 400U, NULL));
    l = layout_for(480U, 360U);
    /* Everything sits inside the panel and the buttons below the rows. */
    for (i = 0U; i < STARSTRUCK_SETUP_ROWS; ++i) {
        assert(l.rows[i].x >= l.panel.x);
        assert(l.rows[i].y + (int32_t)l.rows[i].height < l.next.y - 18);
        assert(l.controls[i].x + (int32_t)l.controls[i].width <=
               l.panel.x + (int32_t)l.panel.width);
    }
    assert(l.next.y + (int32_t)l.next.height < l.panel.y + (int32_t)l.panel.height - 24);
    assert(l.back.x + (int32_t)l.back.width < l.skip.x);
    assert(l.skip.x + (int32_t)l.skip.width < l.next.x);
    l = layout_for(1920U, 1080U);
    assert(l.panel.width == 620U && l.panel.height == 400U);
}

static void test_full_walk_with_keys_and_clicks(void)
{
    struct starstruck_setup_state s;
    struct starstruck_setup_layout l = layout_for(W, H);

    starstruck_setup_init(&s);
    draw_at(&s, W, H);
    /* Welcome: required, no Back or Skip. */
    assert(!click_rect(&s, &l.back) || starstruck_setup_screen(&s) == 1U);
    assert(starstruck_setup_screen(&s) == 1U);
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_REGION_TIME);
    draw_at(&s, W, H);

    /* Region: move the time zone and turn network time on. */
    assert(click_rect(&s, &l.zone_next));
    assert(strncmp(starstruck_setup_time_zone_name(s.choices.time_zone),
                   "UTC+01:00", 9) == 0);
    assert(click_rect(&s, &l.zone_previous));
    assert(click_rect(&s, &l.zone_previous));
    assert(strncmp(starstruck_setup_time_zone_name(s.choices.time_zone),
                   "UTC-01:00", 9) == 0);
    /* Wraps around both ends of the list. */
    {
        uint32_t i;
        for (i = 0U; i < starstruck_setup_time_zone_count(); ++i)
            assert(click_rect(&s, &l.zone_next));
        assert(strncmp(starstruck_setup_time_zone_name(s.choices.time_zone),
                       "UTC-01:00", 9) == 0);
    }
    assert(click_rect(&s, &l.rows[1]));
    assert(s.choices.network_time_sync == 1U);
    assert(click_rect(&s, &l.next));
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_NETWORK);
    draw_at(&s, W, H);
    key_enter(&s);

    /* Account: nothing typed, Next refuses with a reason. */
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    assert(click_rect(&s, &l.next));
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    assert(s.message != NULL);
    draw_at(&s, W, H);
    type(&s, "Ronan Allen");
    assert(strcmp(s.user_name, "ronan") == 0);
    key_tab(&s);
    assert(s.focus == STARSTRUCK_SETUP_FIELD_USER);
    key_tab(&s);
    type(&s, "abc");
    key_tab(&s);
    type(&s, "abc");
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    assert(strstr(s.message, "at least 4") != NULL);
    /* Fix the password; a mismatch is refused too. */
    assert(click_rect(&s, &l.rows[2]));
    type(&s, "1");
    key_enter(&s);
    assert(strstr(s.message, "match") != NULL);
    key_tab(&s);
    type(&s, "1");
    draw_at(&s, W, H);
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_PRIVACY);
    /* Leaving the account screen wiped what was typed. */
    assert(s.password_set == 1U && s.password_length == 0U && s.confirm_length == 0U);
    assert(all_zero(s.password, sizeof(s.password)));
    assert(all_zero(s.confirm, sizeof(s.confirm)));
    draw_at(&s, W, H);

    /* Privacy: turn location on, then skip, which puts it back off. */
    assert(click_rect(&s, &l.rows[0]));
    assert(s.choices.location_services == 1U);
    assert(click_rect(&s, &l.skip));
    assert(s.choices.location_services == 0U);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_FYXA);

    /* Fyxa: on, then Next. */
    assert(click_rect(&s, &l.rows[1]));
    assert(s.choices.fyxa_enabled == 1U);
    draw_at(&s, W, H);
    key_enter(&s);

    /* Updates: turn checks on. */
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_UPDATES);
    assert(click_rect(&s, &l.rows[0]));
    assert(s.choices.update_check == 1U);
    draw_at(&s, W, H);
    key_enter(&s);

    /* Review: Change Privacy, turn diagnostic history on, Next comes back. */
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_REVIEW);
    draw_at(&s, W, H);
    assert(click_rect(&s, &l.controls[3]));
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_PRIVACY);
    assert(click_rect(&s, &l.rows[1]));
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_REVIEW);
    /* Change Account: the password is already set, so empty boxes are fine. */
    assert(click_rect(&s, &l.controls[2]));
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    draw_at(&s, W, H);
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_REVIEW);

    /* Finish. */
    assert(click_rect(&s, &l.next));
    assert(starstruck_setup_finished(&s));
    assert(strcmp(s.display_name, "Ronan Allen") == 0);
    assert(strcmp(s.user_name, "ronan") == 0);
    assert(s.choices.network_time_sync == 1U);
    assert(s.choices.location_services == 0U);
    assert(s.choices.diagnostic_history == 1U);
    assert(s.choices.fyxa_enabled == 1U);
    assert(s.choices.update_check == 1U);
    /* Nothing more is accepted. */
    assert(!click_rect(&s, &l.next));
    assert(!starstruck_setup_key(&s, 'x', 0x2DU, 0U, 0U));

    starstruck_setup_wipe(&s);
    assert(all_zero((const char *)&s, sizeof(s)));
}

static void test_back_from_account_wipes_password(void)
{
    struct starstruck_setup_state s;
    starstruck_setup_init(&s);
    key_enter(&s);
    key_enter(&s);
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    type(&s, "Nova");
    key_tab(&s);
    key_tab(&s);
    type(&s, "secret1");
    assert(s.password_length == 7U);
    assert(starstruck_setup_key(&s, 0, 0x01U, 0U, 0U) == 0); /* Esc does nothing */
    {
        struct starstruck_setup_layout l = layout_for(W, H);
        assert(click_rect(&s, &l.back));
    }
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_NETWORK);
    assert(s.password_length == 0U && all_zero(s.password, sizeof(s.password)));
    assert(s.password_set == 0U);
    /* The names survive Back. */
    assert(strcmp(s.display_name, "Nova") == 0);
}

static void test_name_rules_reach_the_screen(void)
{
    struct starstruck_setup_state s;
    starstruck_setup_init(&s);
    key_enter(&s);
    key_enter(&s);
    key_enter(&s);
    type(&s, "Root");
    assert(strcmp(s.user_name, "root1") == 0);
    key_tab(&s);
    /* Edit the suggestion into a reserved name. */
    assert(starstruck_setup_key(&s, 0, 0x0EU, 0U, 0U));
    assert(strcmp(s.user_name, "root") == 0);
    key_tab(&s);
    type(&s, "pass");
    key_tab(&s);
    type(&s, "pass");
    key_enter(&s);
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT);
    assert(strstr(s.message, "belongs to the system") != NULL);
    /* Ctrl and Alt combinations don't type. */
    s.focus = STARSTRUCK_SETUP_FIELD_USER;
    assert(starstruck_setup_key(&s, 'a', 0x1EU, 0U, 0x02U) == 0);
    assert(strcmp(s.user_name, "root") == 0);
    /* Clearing the user name goes back to suggesting one. */
    {
        uint32_t guard = 0U;
        while (s.user_edited != 0U && guard++ < 64U)
            (void)starstruck_setup_key(&s, 0, 0x0EU, 0U, 0U);
    }
    assert(s.user_edited == 0U);
    assert(strcmp(s.user_name, "root1") == 0);
    s.focus = STARSTRUCK_SETUP_FIELD_DISPLAY;
    type(&s, "x");
    assert(strcmp(s.user_name, "rootx") == 0);
    /* Only printable ASCII is typed, and fields stop at their limits. */
    s.focus = STARSTRUCK_SETUP_FIELD_USER;
    assert(starstruck_setup_key(&s, 0x7FU, 0x53U, 0U, 0U) == 0);
    {
        uint32_t i;
        for (i = 0U; i < 80U; ++i)
            (void)starstruck_setup_key(&s, 'a', 0x1EU, 0U, 0U);
    }
    assert(s.user_length == STARSTRUCK_SETUP_USER_MAX);
    assert(s.user_name[STARSTRUCK_SETUP_USER_MAX] == '\0');
}

static void test_draw_sizes(void)
{
    struct starstruck_setup_state s;
    uint32_t n;
    starstruck_setup_init(&s);
    assert(s.privacy_saved == 0U);
    draw_at(&s, 320U, 200U); /* too small: draws a note only */
    s.privacy_saved = 1U; /* the other footer line */
    draw_at(&s, 480U, 360U);
    s.privacy_saved = 0U;
    for (n = 0U; n < 8U; ++n) {
        draw_at(&s, 480U, 360U);
        draw_at(&s, 1280U, 800U);
        if (starstruck_setup_screen(&s) == STARSTRUCK_SETUP_ACCOUNT) {
            type(&s, "A very long display name that goes on and on and on and on");
            key_tab(&s);
            key_tab(&s);
            type(&s, "longpassword");
            key_tab(&s);
            type(&s, "longpassword");
        }
        key_enter(&s);
    }
    assert(starstruck_setup_screen(&s) == STARSTRUCK_SETUP_REVIEW);
    draw_at(&s, 480U, 360U);
    starstruck_setup_draw(NULL, &s);
    starstruck_setup_init(NULL);
    assert(starstruck_setup_screen(NULL) == 0U);
}

int main(void)
{
    test_defaults_match_the_conf_file();
    test_layout();
    test_full_walk_with_keys_and_clicks();
    test_back_from_account_wipes_password();
    test_name_rules_reach_the_screen();
    test_draw_sizes();
    printf("x86-64 first-boot setup screen tests passed\n");
    return 0;
}
