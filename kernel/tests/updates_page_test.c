#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "updates_page.h"
#include "setup_defaults_conf.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The Updates page's area inside the default Settings window. */
#define AREA_W 354U
#define AREA_H 258U

/* A fake update service: a fixed view, and it records the last command. */
struct fake {
    struct starstruck_update_view view;
    uint32_t last_command;
    uint32_t last_arg;
    uint32_t calls;
    uint32_t answer;
};

static int fake_view(void *context, struct starstruck_update_view *out)
{
    *out = ((struct fake *)context)->view;
    return 1;
}

static uint32_t fake_command(void *context, uint32_t command, uint32_t arg)
{
    struct fake *f = (struct fake *)context;
    f->last_command = command;
    f->last_arg = arg;
    ++f->calls;
    return f->answer;
}

static int click_action(struct starstruck_updates_page *page,
                        const struct starstruck_update_backend *backend)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_updates_page_action_rect(page, AREA_W, AREA_H, &x, &y, &w));
    return starstruck_updates_page_click(page, backend, AREA_W, AREA_H, x + 3, y + 3);
}

static int click_switch(struct starstruck_updates_page *page,
                        const struct starstruck_update_backend *backend,
                        uint32_t which)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_updates_page_switch_rect(AREA_W, AREA_H, which, &x, &y, &w));
    return starstruck_updates_page_click(page, backend, AREA_W, AREA_H,
                                         x + (int32_t)w - 20, y + 8);
}

static int click_rollback(struct starstruck_updates_page *page,
                          const struct starstruck_update_backend *backend)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_updates_page_rollback_rect(page, AREA_W, AREA_H, &x, &y, &w));
    return starstruck_updates_page_click(page, backend, AREA_W, AREA_H, x + 3, y + 3);
}

static void check_draw_inside(const struct starstruck_updates_page *page,
                              uint32_t min_painted)
{
    struct starstruck_framebuffer_info fb = {0xE0000000ULL,
        (uint64_t)SCREEN_W * SCREEN_H * 4U, SCREEN_W, SCREEN_H, SCREEN_W,
        STARSTRUCK_PIXEL_FORMAT_BGRX8, 0, 0, 0, 0};
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, 4U);
    const int32_t ax = 120, ay = 60;
    uint32_t px, py, painted = 0U;
    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, fb.byte_size, &fb));
    starstruck_updates_page_draw(&renderer, ax, ay, AREA_W, AREA_H, page);
    for (py = 0U; py < SCREEN_H; ++py)
        for (px = 0U; px < SCREEN_W; ++px)
            if (pixels[py * SCREEN_W + px] != 0U) {
                assert((int32_t)px >= ax && px < ax + AREA_W);
                assert((int32_t)py >= ay && py < ay + AREA_H);
                ++painted;
            }
    assert(painted >= min_painted);
    /* Too small, or nothing to draw with: nothing at all. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * 4U);
    starstruck_updates_page_draw(&renderer, ax, ay, 200U, AREA_H, page);
    starstruck_updates_page_draw(&renderer, ax, ay, AREA_W, 100U, page);
    starstruck_updates_page_draw(&renderer, ax, ay, AREA_W, AREA_H, 0);
    starstruck_updates_page_draw(0, ax, ay, AREA_W, AREA_H, page);
    for (px = 0U; px < SCREEN_W * SCREEN_H; ++px)
        assert(pixels[px] == 0U);
    free(pixels);
}

int main(void)
{
    struct starstruck_update_placeholder placeholder;
    struct starstruck_update_backend backend, none, fake_backend;
    struct starstruck_updates_page page;
    struct fake fake;
    char text[40];
    int32_t x, y;
    uint32_t w, i;

    /* Times read as UTC dates. */
    assert(starstruck_updates_page_format_time(0U, text, sizeof(text)) == 16U);
    assert(strcmp(text, "1970-01-01 00:00") == 0);
    starstruck_updates_page_format_time(1781491800ULL, text, sizeof(text));
    assert(strcmp(text, "2026-06-15 02:50") == 0);
    starstruck_updates_page_format_time(951782400ULL, text, sizeof(text));
    assert(strcmp(text, "2000-02-29 00:00") == 0);
    starstruck_updates_page_format_time(1798761599ULL, text, sizeof(text));
    assert(strcmp(text, "2026-12-31 23:59") == 0);
    starstruck_updates_page_format_time(1798761599ULL, text, 5U);
    assert(strcmp(text, "2026") == 0);

    /* The placeholder: setup defaults, a dev build, sample data. */
    starstruck_update_placeholder_init(&placeholder, &backend);
    starstruck_updates_page_init(&page);
    assert(page.have_view == 0U);
    assert(starstruck_updates_page_click(&page, &backend, AREA_W, AREA_H, 5, 5) == 0);
    starstruck_updates_page_refresh(&page, &backend);
    assert(page.have_view == 1U && page.view.sample_data == 1U);
    assert(page.view.auto_check == 0U && page.view.install_automatic == 0U &&
           page.view.recovery_point == 1U);
    /* Same values as setup-defaults.conf, the file the default check reads. */
    assert(page.view.auto_check == (uint32_t)starstruck_setup_default("UPDATE_CHECK"));
    assert(page.view.install_automatic ==
           (uint32_t)starstruck_setup_default("UPDATE_AUTO_INSTALL"));
    assert(page.view.recovery_point ==
           (uint32_t)starstruck_setup_default("UPDATE_RECOVERY_POINT"));
    assert(page.view.status == STARSTRUCK_UPDATE_STATUS_CHECKS_OFF);
    assert(page.view.rollback == STARSTRUCK_UPDATE_ROLLBACK_NO_PREVIOUS);
    assert(page.view.current_release == 0U);
    check_draw_inside(&page, 3000U);

    /* Check now answers honestly: nothing is connected. */
    assert(starstruck_updates_page_action(&page) == STARSTRUCK_UPDATE_CHECK_NOW);
    assert(click_action(&page, &backend) == 1);
    assert(page.result == STARSTRUCK_UPDATES_PAGE_RESULT_ERROR &&
           page.error == STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED);

    /* Switches flip and are remembered; turning checks on changes the top line. */
    assert(click_switch(&page, &backend, STARSTRUCK_UPDATES_PAGE_AUTO_CHECK) == 1);
    assert(page.result == STARSTRUCK_UPDATES_PAGE_RESULT_DONE);
    assert(page.view.auto_check == 1U &&
           page.view.status == STARSTRUCK_UPDATE_STATUS_UP_TO_DATE);
    assert(click_switch(&page, &backend, STARSTRUCK_UPDATES_PAGE_INSTALL_AUTOMATIC) == 1);
    assert(page.view.install_automatic == 1U);
    assert(click_switch(&page, &backend, STARSTRUCK_UPDATES_PAGE_RECOVERY_POINT) == 1);
    assert(page.view.recovery_point == 0U);
    assert(click_switch(&page, &backend, STARSTRUCK_UPDATES_PAGE_AUTO_CHECK) == 1);
    assert(page.view.auto_check == 0U &&
           page.view.status == STARSTRUCK_UPDATE_STATUS_CHECKS_OFF);
    assert(placeholder.state.generation > 1U);

    /* Roll back is greyed out with no previous version. */
    assert(click_rollback(&page, &backend) == 0);
    assert(page.rollback_armed == 0U);
    /* A press on empty space changes nothing. */
    assert(starstruck_updates_page_click(&page, &backend, AREA_W, AREA_H, 2, 2) == 0);

    /* Rows sit one under the other, above roll back, inside the area. */
    for (i = 0U; i < STARSTRUCK_UPDATES_PAGE_SWITCHES; ++i) {
        assert(starstruck_updates_page_switch_rect(AREA_W, AREA_H, i, &x, &y, &w));
        assert(x == 0 && w == AREA_W);
        assert(y == STARSTRUCK_UPDATES_PAGE_SWITCH_Y +
               (int32_t)i * STARSTRUCK_UPDATES_PAGE_SWITCH_STEP);
        assert(y + (int32_t)STARSTRUCK_UPDATES_PAGE_SWITCH_ROW_HEIGHT <=
               STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y);
    }
    assert(!starstruck_updates_page_switch_rect(AREA_W, AREA_H, 3U, 0, 0, 0));
    assert(!starstruck_updates_page_switch_rect(100U, AREA_H, 0U, 0, 0, 0));
    assert(starstruck_updates_page_action_rect(&page, AREA_W, AREA_H, &x, &y, &w));
    assert(x + (int32_t)w <= (int32_t)AREA_W &&
           y >= STARSTRUCK_UPDATES_PAGE_CARD_Y &&
           y + (int32_t)STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT <=
               STARSTRUCK_UPDATES_PAGE_CARD_Y + (int32_t)STARSTRUCK_UPDATES_PAGE_CARD_HEIGHT);

    /* No backend: nothing to show, and presses go nowhere. */
    memset(&none, 0, sizeof(none));
    starstruck_updates_page_refresh(&page, &none);
    assert(page.have_view == 0U);
    assert(starstruck_update_command(&none, STARSTRUCK_UPDATE_CHECK_NOW, 0U) ==
           STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED);
    assert(starstruck_update_command(0, STARSTRUCK_UPDATE_CHECK_NOW, 0U) ==
           STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED);
    check_draw_inside(&page, 200U);

    /* A real service: each top line gets its own button. */
    memset(&fake, 0, sizeof(fake));
    fake_backend.context = &fake;
    fake_backend.view = fake_view;
    fake_backend.command = fake_command;
    fake.view.current_release = 41U;
    fake.view.status_release = 42U;
    fake.view.status_time = 1781491800ULL;
    fake.view.rollback = STARSTRUCK_UPDATE_ROLLBACK_PREVIOUS_HAS_HOLES;
    {
        static const uint32_t expect[STARSTRUCK_UPDATE_STATUS_COUNT] = {
            STARSTRUCK_UPDATE_COMMAND_COUNT, STARSTRUCK_UPDATE_RESTART_NOW,
            STARSTRUCK_UPDATE_INSTALL_NOW, STARSTRUCK_UPDATE_CHECK_NOW,
            STARSTRUCK_UPDATE_RESUME, STARSTRUCK_UPDATE_CHECK_NOW,
            STARSTRUCK_UPDATE_CHECK_NOW
        };
        for (i = 0U; i < STARSTRUCK_UPDATE_STATUS_COUNT; ++i) {
            fake.view.status = (uint8_t)i;
            starstruck_updates_page_refresh(&page, &fake_backend);
            assert(page.have_view == 1U);
            assert(starstruck_updates_page_action(&page) == expect[i]);
            check_draw_inside(&page, 3000U);
            if (expect[i] == STARSTRUCK_UPDATE_COMMAND_COUNT) {
                assert(!starstruck_updates_page_action_rect(&page, AREA_W, AREA_H,
                       0, 0, 0));
                continue;
            }
            fake.calls = 0U;
            fake.answer = STARSTRUCK_UPDATE_OK;
            assert(click_action(&page, &fake_backend) == 1);
            assert(fake.calls == 1U && fake.last_command == expect[i]);
            assert(page.result == STARSTRUCK_UPDATES_PAGE_RESULT_DONE);
        }
    }

    /* Errors from the service are shown, not hidden. */
    fake.view.status = STARSTRUCK_UPDATE_STATUS_UPDATE_READY;
    fake.answer = STARSTRUCK_UPDATE_ERROR_BUSY;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(click_action(&page, &fake_backend) == 1);
    assert(page.result == STARSTRUCK_UPDATES_PAGE_RESULT_ERROR &&
           page.error == STARSTRUCK_UPDATE_ERROR_BUSY);
    check_draw_inside(&page, 3000U);
    /* An answer out of range reads as not connected. */
    fake.answer = 200U;
    assert(click_action(&page, &fake_backend) == 1);
    assert(page.error == STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED);
    /* A view out of range is not trusted. */
    fake.view.status = 77U;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(page.have_view == 0U);
    fake.view.status = STARSTRUCK_UPDATE_STATUS_CHECKS_OFF;
    fake.view.rollback = 9U;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(page.have_view == 0U);

    /* Roll back that is not safe stays greyed out and sends nothing. */
    fake.view.rollback = STARSTRUCK_UPDATE_ROLLBACK_PREVIOUS_HAS_HOLES;
    starstruck_updates_page_refresh(&page, &fake_backend);
    fake.calls = 0U;
    assert(click_rollback(&page, &fake_backend) == 0 && fake.calls == 0U);

    /* Safe roll back asks once: first press arms, second sends. */
    fake.view.rollback = STARSTRUCK_UPDATE_ROLLBACK_AVAILABLE;
    fake.view.rollback_release = 40U;
    fake.answer = STARSTRUCK_UPDATE_OK;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(click_rollback(&page, &fake_backend) == 1);
    assert(page.rollback_armed == 1U && fake.calls == 0U);
    check_draw_inside(&page, 3000U);
    /* Pressing elsewhere puts the question away without sending anything. */
    assert(starstruck_updates_page_click(&page, &fake_backend, AREA_W, AREA_H, 2, 2) == 1);
    assert(page.rollback_armed == 0U && fake.calls == 0U);
    assert(click_rollback(&page, &fake_backend) == 1);
    assert(click_rollback(&page, &fake_backend) == 1);
    assert(fake.calls == 1U && fake.last_command == STARSTRUCK_UPDATE_ROLL_BACK);
    assert(page.rollback_armed == 0U &&
           page.result == STARSTRUCK_UPDATES_PAGE_RESULT_DONE);
    /* If roll back stops being safe while armed, the question goes away. */
    assert(click_rollback(&page, &fake_backend) == 1 && page.rollback_armed == 1U);
    fake.view.rollback = STARSTRUCK_UPDATE_ROLLBACK_IN_PROGRESS;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(page.rollback_armed == 0U);

    /* Switches send the opposite of what they show. */
    fake.view.auto_check = 1U;
    starstruck_updates_page_refresh(&page, &fake_backend);
    assert(click_switch(&page, &fake_backend, STARSTRUCK_UPDATES_PAGE_AUTO_CHECK) == 1);
    assert(fake.last_command == STARSTRUCK_UPDATE_SET_AUTO_CHECK && fake.last_arg == 0U);
    assert(click_switch(&page, &fake_backend, STARSTRUCK_UPDATES_PAGE_RECOVERY_POINT) == 1);
    assert(fake.last_command == STARSTRUCK_UPDATE_SET_RECOVERY_POINT && fake.last_arg == 1U);

    puts("x86-64 Settings Updates page tests passed");
    return 0;
}
