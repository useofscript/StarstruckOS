#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "security_page.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The Security page's area inside the default Settings window. */
#define AREA_W 354U
#define AREA_H 258U

/* A fake security service: a fixed view, and it records the last command. */
struct fake {
    struct starstruck_security_view view;
    uint32_t last_command;
    uint32_t calls;
    uint32_t answer;
};

static int fake_view(void *context, struct starstruck_security_view *out)
{
    *out = ((struct fake *)context)->view;
    return 1;
}

static uint32_t fake_command(void *context, uint32_t command)
{
    struct fake *f = (struct fake *)context;
    f->last_command = command;
    ++f->calls;
    return f->answer;
}

static int click_button(struct starstruck_security_page *page,
                        const struct starstruck_security_backend *backend,
                        uint32_t button)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_security_page_button_rect(page, AREA_W, AREA_H, button,
                                                &x, &y, &w));
    return starstruck_security_page_click(page, backend, AREA_W, AREA_H, x + 3, y + 3);
}

static void check_draw_inside(const struct starstruck_security_page *page,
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
    starstruck_security_page_draw(&renderer, ax, ay, AREA_W, AREA_H, page);
    for (py = 0U; py < SCREEN_H; ++py)
        for (px = 0U; px < SCREEN_W; ++px)
            if (pixels[py * SCREEN_W + px] != 0U) {
                assert((int32_t)px >= ax && px < ax + AREA_W);
                assert((int32_t)py >= ay && py < ay + AREA_H);
                ++painted;
            }
    assert(painted >= min_painted);
    /* The smallest allowed area also stays inside itself. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * 4U);
    starstruck_security_page_draw(&renderer, ax, ay,
        STARSTRUCK_SECURITY_PAGE_MIN_WIDTH, STARSTRUCK_SECURITY_PAGE_MIN_HEIGHT, page);
    for (py = 0U; py < SCREEN_H; ++py)
        for (px = 0U; px < SCREEN_W; ++px)
            if (pixels[py * SCREEN_W + px] != 0U) {
                assert((int32_t)px >= ax &&
                       px < ax + STARSTRUCK_SECURITY_PAGE_MIN_WIDTH);
                assert((int32_t)py >= ay &&
                       py < ay + STARSTRUCK_SECURITY_PAGE_MIN_HEIGHT);
            }
    /* Too small, or nothing to draw with: nothing at all. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * 4U);
    starstruck_security_page_draw(&renderer, ax, ay, 200U, AREA_H, page);
    starstruck_security_page_draw(&renderer, ax, ay, AREA_W, 100U, page);
    starstruck_security_page_draw(&renderer, ax, ay, AREA_W, AREA_H, 0);
    starstruck_security_page_draw(0, ax, ay, AREA_W, AREA_H, page);
    for (px = 0U; px < SCREEN_W * SCREEN_H; ++px)
        assert(pixels[px] == 0U);
    free(pixels);
}

int main(void)
{
    struct starstruck_security_placeholder placeholder;
    struct starstruck_security_backend backend, none, fake_backend;
    struct starstruck_security_page page;
    struct fake fake;
    int32_t x, y;
    uint32_t w, i;

    assert(sizeof(struct starstruck_security_view) == 32U);

    /* The placeholder claims nothing: every fact unknown, sample data. */
    starstruck_security_placeholder_init(&placeholder, &backend);
    starstruck_security_page_init(&page);
    assert(page.have_view == 0U);
    assert(starstruck_security_page_click(&page, &backend, AREA_W, AREA_H, 5, 5) == 0);
    starstruck_security_page_refresh(&page, &backend);
    assert(page.have_view == 1U && page.view.sample_data == 1U);
    assert(page.view.secure_boot == STARSTRUCK_SECURITY_SECURE_BOOT_UNKNOWN);
    assert(page.view.boot_check == STARSTRUCK_SECURITY_BOOT_CHECK_UNKNOWN);
    assert(page.view.recovery == STARSTRUCK_SECURITY_RECOVERY_UNKNOWN);
    assert(page.view.last_problem == STARSTRUCK_SECURITY_PROBLEM_UNKNOWN);
    assert(page.view.threat_check == STARSTRUCK_SECURITY_THREAT_NOT_BUILT);
    assert(page.view.recovery_points == 0U);
    for (i = 0U; i < STARSTRUCK_SECURITY_PAGE_ROWS; ++i)
        assert(starstruck_security_page_tone(&page, i) ==
               STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN);
    check_draw_inside(&page, 3000U);

    /* Make one answers honestly: nothing is connected. */
    assert(click_button(&page, &backend, STARSTRUCK_SECURITY_PAGE_MAKE_POINT) == 1);
    assert(page.result == STARSTRUCK_SECURITY_PAGE_RESULT_ERROR &&
           page.error == STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED);
    check_draw_inside(&page, 3000U);
    /* Open recovery is greyed out while recovery is unknown. */
    assert(!starstruck_security_page_recovery_usable(&page));
    assert(click_button(&page, &backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 0);
    assert(page.recovery_armed == 0U);
    /* A press on empty space changes nothing. */
    assert(starstruck_security_page_click(&page, &backend, AREA_W, AREA_H, 2, 2) == 0);

    /* Rows sit one under the other, above the recovery card. */
    for (i = 0U; i < STARSTRUCK_SECURITY_PAGE_ROWS; ++i) {
        assert(starstruck_security_page_row_rect(AREA_W, AREA_H, i, &x, &y, &w));
        assert(x == 0 && w == AREA_W);
        assert(y == STARSTRUCK_SECURITY_PAGE_ROW_Y +
               (int32_t)i * STARSTRUCK_SECURITY_PAGE_ROW_STEP);
        assert(y + (int32_t)STARSTRUCK_SECURITY_PAGE_ROW_HEIGHT <=
               STARSTRUCK_SECURITY_PAGE_RECOVERY_Y);
    }
    assert(!starstruck_security_page_row_rect(AREA_W, AREA_H, 5U, 0, 0, 0));
    assert(!starstruck_security_page_row_rect(100U, AREA_H, 0U, 0, 0, 0));
    /* Both buttons fit in the card, one under the other. */
    for (i = 0U; i < STARSTRUCK_SECURITY_PAGE_BUTTONS; ++i) {
        assert(starstruck_security_page_button_rect(&page, AREA_W, AREA_H, i,
                                                    &x, &y, &w));
        assert(x > 0 && x + (int32_t)w <= (int32_t)AREA_W);
        assert(y >= STARSTRUCK_SECURITY_PAGE_RECOVERY_Y);
        assert(y + (int32_t)STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT <=
               STARSTRUCK_SECURITY_PAGE_RECOVERY_Y +
               (int32_t)STARSTRUCK_SECURITY_PAGE_RECOVERY_HEIGHT);
    }
    assert(!starstruck_security_page_button_rect(&page, AREA_W, AREA_H, 2U, 0, 0, 0));
    assert(STARSTRUCK_SECURITY_PAGE_RECOVERY_Y +
           (int32_t)STARSTRUCK_SECURITY_PAGE_RECOVERY_HEIGHT <=
           (int32_t)STARSTRUCK_SECURITY_PAGE_MIN_HEIGHT);

    /* No backend: nothing to show, and presses go nowhere. */
    memset(&none, 0, sizeof(none));
    starstruck_security_page_refresh(&page, &none);
    assert(page.have_view == 0U);
    assert(!starstruck_security_page_button_rect(&page, AREA_W, AREA_H, 0U, 0, 0, 0));
    assert(starstruck_security_command(&none, STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT) ==
           STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED);
    assert(starstruck_security_command(0, STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT) ==
           STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED);
    assert(starstruck_security_command(&backend, 9U) ==
           STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED);
    check_draw_inside(&page, 200U);

    /* A real service: every state of every row draws and gets its tone. */
    memset(&fake, 0, sizeof(fake));
    fake_backend.context = &fake;
    fake_backend.view = fake_view;
    fake_backend.command = fake_command;
    fake.view.last_problem_time = 1781491800ULL;
    fake.view.last_recovery_point_time = 1781491800ULL;
    fake.view.recovery_points = 3U;
    for (i = 0U; i < STARSTRUCK_SECURITY_SECURE_BOOT_COUNT; ++i) {
        fake.view.secure_boot = (uint8_t)i;
        starstruck_security_page_refresh(&page, &fake_backend);
        check_draw_inside(&page, 3000U);
    }
    fake.view.secure_boot = STARSTRUCK_SECURITY_SECURE_BOOT_ON;
    fake.view.boot_check = STARSTRUCK_SECURITY_BOOT_CHECK_UNVERIFIED;
    fake.view.recovery = STARSTRUCK_SECURITY_RECOVERY_DAMAGED;
    fake.view.last_problem = STARSTRUCK_SECURITY_PROBLEM_UPDATE_UNDONE;
    fake.view.threat_check = STARSTRUCK_SECURITY_THREAT_OFF;
    starstruck_security_page_refresh(&page, &fake_backend);
    assert(starstruck_security_page_tone(&page, STARSTRUCK_SECURITY_PAGE_SECURE_BOOT) ==
           STARSTRUCK_SECURITY_PAGE_TONE_GOOD);
    assert(starstruck_security_page_tone(&page, STARSTRUCK_SECURITY_PAGE_BOOT_CHECK) ==
           STARSTRUCK_SECURITY_PAGE_TONE_WARN);
    assert(starstruck_security_page_tone(&page, STARSTRUCK_SECURITY_PAGE_RECOVERY) ==
           STARSTRUCK_SECURITY_PAGE_TONE_BAD);
    assert(starstruck_security_page_tone(&page, STARSTRUCK_SECURITY_PAGE_LAST_PROBLEM) ==
           STARSTRUCK_SECURITY_PAGE_TONE_WARN);
    assert(starstruck_security_page_tone(&page, STARSTRUCK_SECURITY_PAGE_THREAT_CHECK) ==
           STARSTRUCK_SECURITY_PAGE_TONE_WARN);
    assert(starstruck_security_page_tone(&page, 9U) ==
           STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN);
    check_draw_inside(&page, 3000U);
    for (i = 0U; i < STARSTRUCK_SECURITY_PROBLEM_COUNT; ++i) {
        fake.view.last_problem = (uint8_t)i;
        fake.view.last_problem_time = (i % 2U) != 0U ? 1781491800ULL : 0U;
        starstruck_security_page_refresh(&page, &fake_backend);
        check_draw_inside(&page, 3000U);
    }
    fake.view.last_problem = STARSTRUCK_SECURITY_PROBLEM_NONE;
    fake.view.recovery = STARSTRUCK_SECURITY_RECOVERY_MISSING;
    fake.view.threat_check = STARSTRUCK_SECURITY_THREAT_ON;
    fake.view.boot_check = STARSTRUCK_SECURITY_BOOT_CHECK_VERIFIED;
    starstruck_security_page_refresh(&page, &fake_backend);
    for (i = 0U; i < STARSTRUCK_SECURITY_PAGE_ROWS; ++i)
        if (i != STARSTRUCK_SECURITY_PAGE_RECOVERY)
            assert(starstruck_security_page_tone(&page, i) ==
                   STARSTRUCK_SECURITY_PAGE_TONE_GOOD);
    check_draw_inside(&page, 3000U);

    /* A view out of range is not trusted, field by field. */
    {
        uint8_t *fields[5];
        fields[0] = &fake.view.secure_boot;
        fields[1] = &fake.view.boot_check;
        fields[2] = &fake.view.recovery;
        fields[3] = &fake.view.last_problem;
        fields[4] = &fake.view.threat_check;
        for (i = 0U; i < 5U; ++i) {
            uint8_t keep = *fields[i];
            *fields[i] = 77U;
            starstruck_security_page_refresh(&page, &fake_backend);
            assert(page.have_view == 0U);
            *fields[i] = keep;
        }
    }

    /* Make one sends, and errors from the service are shown. */
    fake.answer = STARSTRUCK_SECURITY_OK;
    starstruck_security_page_refresh(&page, &fake_backend);
    assert(page.have_view == 1U);
    fake.calls = 0U;
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_MAKE_POINT) == 1);
    assert(fake.calls == 1U &&
           fake.last_command == STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT);
    assert(page.result == STARSTRUCK_SECURITY_PAGE_RESULT_DONE);
    check_draw_inside(&page, 3000U);
    fake.answer = STARSTRUCK_SECURITY_ERROR_NO_SPACE;
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_MAKE_POINT) == 1);
    assert(page.result == STARSTRUCK_SECURITY_PAGE_RESULT_ERROR &&
           page.error == STARSTRUCK_SECURITY_ERROR_NO_SPACE);
    check_draw_inside(&page, 3000U);
    fake.answer = 200U;
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_MAKE_POINT) == 1);
    assert(page.error == STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED);

    /* Recovery missing: open recovery is greyed out and sends nothing. */
    fake.calls = 0U;
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 0);
    assert(fake.calls == 0U && page.recovery_armed == 0U);

    /* Recovery ready: first press asks, second sends. */
    fake.view.recovery = STARSTRUCK_SECURITY_RECOVERY_READY;
    fake.answer = STARSTRUCK_SECURITY_OK;
    starstruck_security_page_refresh(&page, &fake_backend);
    assert(starstruck_security_page_recovery_usable(&page));
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 1);
    assert(page.recovery_armed == 1U && fake.calls == 0U);
    check_draw_inside(&page, 3000U);
    /* Pressing elsewhere puts the question away without sending anything. */
    assert(starstruck_security_page_click(&page, &fake_backend, AREA_W, AREA_H, 2, 2) == 1);
    assert(page.recovery_armed == 0U && fake.calls == 0U);
    /* So does Make one, which then does its own job. */
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 1);
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_MAKE_POINT) == 1);
    assert(page.recovery_armed == 0U && fake.calls == 1U &&
           fake.last_command == STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT);
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 1);
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 1);
    assert(fake.calls == 2U &&
           fake.last_command == STARSTRUCK_SECURITY_RESTART_TO_RECOVERY);
    assert(page.recovery_armed == 0U &&
           page.result == STARSTRUCK_SECURITY_PAGE_RESULT_DONE);
    /* If recovery stops being ready while armed, the question goes away. */
    assert(click_button(&page, &fake_backend, STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY) == 1);
    assert(page.recovery_armed == 1U);
    fake.view.recovery = STARSTRUCK_SECURITY_RECOVERY_DAMAGED;
    starstruck_security_page_refresh(&page, &fake_backend);
    assert(page.recovery_armed == 0U);

    puts("x86-64 Settings Security page tests passed");
    return 0;
}
