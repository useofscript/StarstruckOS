#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sound_page.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The Sound page's area inside the default Settings window. */
#define AREA_W 354U
#define AREA_H 258U

static int click_row(struct starstruck_sound_page *page,
                     const struct starstruck_audio_backend *backend,
                     uint32_t direction, uint32_t index)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_sound_page_row_rect(page, AREA_W, AREA_H, direction, index,
                                          &x, &y, &w));
    return starstruck_sound_page_click(page, backend, AREA_W, AREA_H, x + 20, y + 5);
}

static int click_button(struct starstruck_sound_page *page,
                        const struct starstruck_audio_backend *backend,
                        uint32_t button)
{
    int32_t x, y;
    uint32_t w;
    assert(starstruck_sound_page_button_rect(AREA_W, AREA_H, button, &x, &y, &w));
    return starstruck_sound_page_click(page, backend, AREA_W, AREA_H, x + 4, y + 4);
}

static int refuse(void *context, uint32_t a, uint32_t b)
{
    (void)context; (void)a; (void)b;
    return 0;
}

int main(void)
{
    struct starstruck_audio_placeholder placeholder;
    struct starstruck_audio_backend backend, empty, refusing;
    struct starstruck_sound_page page;
    const struct starstruck_audio_device *device;
    uint32_t direction = 9U;
    int32_t x, y;
    uint32_t w;

    starstruck_audio_placeholder_init(&placeholder, &backend);
    starstruck_sound_page_init(&page);
    assert(page.have_snapshot == 0U && page.selected_id == 0U);
    assert(starstruck_sound_page_selected(&page, 0) == 0);

    /* Showing the page picks the default output and reads its driver. */
    starstruck_sound_page_refresh(&page, &backend);
    assert(page.have_snapshot == 1U && page.have_driver == 1U);
    device = starstruck_sound_page_selected(&page, &direction);
    assert(device != 0 && device->id == 1U && direction == STARSTRUCK_AUDIO_OUTPUT);
    assert(strcmp(page.driver.driver, "SAMPLE DRIVER") == 0);
    assert(strcmp(page.driver.bus, "PCI") == 0);

    /* Rows sit one under the other, inputs below outputs. */
    assert(starstruck_sound_page_row_rect(&page, AREA_W, AREA_H,
           STARSTRUCK_AUDIO_OUTPUT, 0U, &x, &y, &w));
    assert(x == 0 && y == STARSTRUCK_SOUND_PAGE_LIST_Y + STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT &&
           w == AREA_W);
    {
        int32_t iy;
        assert(starstruck_sound_page_row_rect(&page, AREA_W, AREA_H,
               STARSTRUCK_AUDIO_INPUT, 0U, 0, &iy, 0));
        assert(iy > y + 2 * STARSTRUCK_SOUND_PAGE_ROW_STEP);
        assert(iy + (int32_t)STARSTRUCK_SOUND_PAGE_ROW_HEIGHT <
               (int32_t)AREA_H - STARSTRUCK_SOUND_PAGE_DETAILS_FROM_BOTTOM);
    }
    assert(!starstruck_sound_page_row_rect(&page, AREA_W, AREA_H,
           STARSTRUCK_AUDIO_OUTPUT, 3U, 0, 0, 0));
    assert(!starstruck_sound_page_row_rect(&page, AREA_W, AREA_H, 2U, 0U, 0, 0, 0));
    assert(!starstruck_sound_page_row_rect(&page, 100U, AREA_H,
           STARSTRUCK_AUDIO_OUTPUT, 0U, 0, 0, 0));
    assert(!starstruck_sound_page_row_rect(0, AREA_W, AREA_H, 0U, 0U, 0, 0, 0));

    /* Buttons sit on one line at the bottom, inside the area. */
    {
        int32_t bx, by, last_end = -1;
        uint32_t bw, b;
        for (b = 0U; b < STARSTRUCK_SOUND_PAGE_BUTTONS; ++b) {
            assert(starstruck_sound_page_button_rect(STARSTRUCK_SOUND_PAGE_MIN_WIDTH,
                   AREA_H, b, &bx, &by, &bw));
            assert(bx > last_end);
            assert(bx + (int32_t)bw <= (int32_t)STARSTRUCK_SOUND_PAGE_MIN_WIDTH);
            assert(by + (int32_t)STARSTRUCK_SOUND_PAGE_BUTTON_HEIGHT <= (int32_t)AREA_H);
            last_end = bx + (int32_t)bw;
        }
        assert(!starstruck_sound_page_button_rect(AREA_W, AREA_H, 3U, 0, 0, 0));
    }

    /* The default device's buttons: making it default or turning it off do nothing. */
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT) == 0);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_TURN_OFF_ON) == 0);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_RESTART) == 1);
    assert(page.result == STARSTRUCK_SOUND_PAGE_RESULT_DONE);

    /* Pick headphones, make them the default. */
    assert(click_row(&page, &backend, STARSTRUCK_AUDIO_OUTPUT, 1U) == 1);
    assert(page.selected_id == 2U && page.result == STARSTRUCK_SOUND_PAGE_RESULT_NONE);
    assert(click_row(&page, &backend, STARSTRUCK_AUDIO_OUTPUT, 1U) == 0);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT) == 1);
    assert(page.result == STARSTRUCK_SOUND_PAGE_RESULT_DONE);
    assert(starstruck_sound_page_selected(&page, 0)->is_default == 1U);
    assert(page.snapshot.devices[STARSTRUCK_AUDIO_OUTPUT][0].is_default == 0U);

    /* Turn the speakers off and on again; an off device can't be made default. */
    assert(click_row(&page, &backend, STARSTRUCK_AUDIO_OUTPUT, 0U) == 1);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_TURN_OFF_ON) == 1);
    device = starstruck_sound_page_selected(&page, 0);
    assert(device->enabled == 0U);
    assert(page.driver.status == STARSTRUCK_AUDIO_DRIVER_NOT_STARTED);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT) == 0);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_RESTART) == 0);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_TURN_OFF_ON) == 1);
    assert(starstruck_sound_page_selected(&page, 0)->enabled == 1U);
    assert(page.driver.status == STARSTRUCK_AUDIO_DRIVER_WORKING);

    /* Inputs work the same way. */
    assert(click_row(&page, &backend, STARSTRUCK_AUDIO_INPUT, 1U) == 1);
    assert(page.selected_id == 12U);
    assert(click_button(&page, &backend, STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT) == 1);
    assert(page.snapshot.devices[STARSTRUCK_AUDIO_INPUT][1].is_default == 1U);

    /* A backend that refuses changes shows it. */
    refusing = backend;
    refusing.set_default = refuse;
    assert(click_row(&page, &refusing, STARSTRUCK_AUDIO_INPUT, 0U) == 1);
    assert(click_button(&page, &refusing, STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT) == 1);
    assert(page.result == STARSTRUCK_SOUND_PAGE_RESULT_REFUSED);

    /* Clicks on empty space, or outside, change nothing. */
    assert(starstruck_sound_page_click(&page, &backend, AREA_W, AREA_H, 5, 5) == 0);
    assert(starstruck_sound_page_click(&page, &backend, AREA_W, AREA_H, -5, 300) == 0);
    assert(starstruck_sound_page_click(0, &backend, AREA_W, AREA_H, 5, 5) == 0);

    /* With no backend there are no devices and nothing to click. */
    memset(&empty, 0, sizeof(empty));
    starstruck_sound_page_refresh(&page, &empty);
    assert(page.have_snapshot == 0U && page.have_driver == 0U);
    assert(starstruck_sound_page_selected(&page, 0) == 0);
    assert(starstruck_sound_page_click(&page, &empty, AREA_W, AREA_H, 20, 60) == 0);
    starstruck_sound_page_refresh(0, &backend);

    /* A picked device that disappears falls back to the default output. */
    starstruck_sound_page_refresh(&page, &backend);
    page.selected_id = 999U;
    starstruck_sound_page_refresh(&page, &backend);
    assert(page.selected_id == 2U);

    /* Drawing stays inside the area, with and without a device picked. */
    {
        struct starstruck_framebuffer_info fb = {0xE0000000ULL,
            (uint64_t)SCREEN_W * SCREEN_H * 4U, SCREEN_W, SCREEN_H, SCREEN_W,
            STARSTRUCK_PIXEL_FORMAT_BGRX8, 0, 0, 0, 0};
        struct starstruck_renderer2d renderer;
        uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, 4U);
        const int32_t ax = 120, ay = 60;
        uint32_t px, py, painted = 0U, pass;
        assert(pixels != 0);
        assert(starstruck_renderer2d_init(&renderer, pixels, fb.byte_size, &fb));
        for (pass = 0U; pass < 2U; ++pass) {
            memset(pixels, 0, SCREEN_W * SCREEN_H * 4U);
            painted = 0U;
            if (pass == 1U) {
                page.result = STARSTRUCK_SOUND_PAGE_RESULT_REFUSED;
                page.selected_id = 0U;
            }
            starstruck_sound_page_draw(&renderer, ax, ay, AREA_W, AREA_H, &page);
            for (py = 0U; py < SCREEN_H; ++py)
                for (px = 0U; px < SCREEN_W; ++px)
                    if (pixels[py * SCREEN_W + px] != 0U) {
                        assert((int32_t)px >= ax && px < ax + AREA_W);
                        assert((int32_t)py >= ay && py < ay + AREA_H);
                        ++painted;
                    }
            assert(painted > (pass == 0U ? 3000U : 500U));
        }
        memset(pixels, 0, SCREEN_W * SCREEN_H * 4U);
        starstruck_sound_page_draw(&renderer, ax, ay, 100U, AREA_H, &page);
        starstruck_sound_page_draw(&renderer, ax, ay, AREA_W, AREA_H, 0);
        starstruck_sound_page_draw(0, ax, ay, AREA_W, AREA_H, &page);
        for (px = 0U; px < SCREEN_W * SCREEN_H; ++px)
            assert(pixels[px] == 0U);
        free(pixels);
    }

    puts("x86-64 Settings Sound page tests passed");
    return 0;
}
