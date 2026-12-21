#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "task_manager_app.h"
#include "desktop_manager.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The default window body: 520 x 290 window minus title bar and frame. */
#define BODY_X 60
#define BODY_Y 70
#define BODY_W 512U
#define BODY_H 258U

#define BIT(app) (1U << ((uint32_t)(app) - 1U))

static struct starstruck_framebuffer_info screen_info(void)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, (uint64_t)SCREEN_W * SCREEN_H * 4ULL,
        SCREEN_W, SCREEN_H, SCREEN_W, STARSTRUCK_PIXEL_FORMAT_BGRX8,
        0U, 0U, 0U, 0U
    };
    return value;
}

static struct starstruck_taskmgr_info sample_info(void)
{
    struct starstruck_taskmgr_info info;
    memset(&info, 0, sizeof(info));
    info.open_apps = BIT(STARSTRUCK_DESKTOP_APP_FILE_EXPLORER) |
        BIT(STARSTRUCK_DESKTOP_APP_TERMINAL) |
        BIT(STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    info.active_app = STARSTRUCK_DESKTOP_APP_TASK_MANAGER;
    info.window_visible = 1U;
    info.memory_total_kib = 2097152U; /* 2 GiB */
    info.memory_used_kib = 524288U;   /* 512 MiB: 25 percent */
    info.tasks_running = 1U;
    info.tasks_ready = 2U;
    info.tasks_waiting = 3U;
    info.uptime_seconds = 90U;
    return info;
}

static void test_init_and_names(void)
{
    struct starstruck_taskmgr_state state;
    memset(&state, 0xA5, sizeof(state));
    starstruck_taskmgr_init(&state);
    assert(state.tab == STARSTRUCK_TASKMGR_TAB_APPS);
    assert(state.selected_app == 0U && state.history_count == 0U);
    assert(state.sampled == 0U);
    /* Far under the 4 KiB per app budget. */
    assert(sizeof(state) < 100U);
    starstruck_taskmgr_init(0);
    assert(strcmp(starstruck_taskmgr_app_name(STARSTRUCK_DESKTOP_APP_TASK_MANAGER),
                  "Task Manager") == 0);
    assert(strcmp(starstruck_taskmgr_app_name(STARSTRUCK_DESKTOP_APP_SETTINGS),
                  "Settings") == 0);
    assert(strcmp(starstruck_taskmgr_app_name(STARSTRUCK_DESKTOP_APP_CALCULATOR),
                  "Calculator") == 0);
    assert(strcmp(starstruck_taskmgr_app_name(STARSTRUCK_DESKTOP_APP_NOTEPAD),
                  "Notepad") == 0);
    assert(strcmp(starstruck_taskmgr_app_name(99U), "") == 0);
}

static void test_sampling_once_a_second(void)
{
    struct starstruck_taskmgr_state state;
    struct starstruck_taskmgr_info info = sample_info();
    uint32_t i;
    starstruck_taskmgr_init(&state);
    assert(starstruck_taskmgr_sample_due(&state, 90U));
    assert(starstruck_taskmgr_sample(&state, &info) == 1);
    assert(state.history_count == 1U && state.history[0] == 25U);
    /* The same second is not sampled twice. */
    assert(!starstruck_taskmgr_sample_due(&state, 90U));
    assert(starstruck_taskmgr_sample(&state, &info) == 0);
    assert(state.history_count == 1U);
    info.uptime_seconds = 91U;
    info.memory_used_kib = info.memory_total_kib; /* full */
    assert(starstruck_taskmgr_sample(&state, &info) == 1);
    assert(state.history[1] == 100U);
    /* The history keeps the last minute and wraps round. */
    for (i = 0U; i < 100U; ++i) {
        info.uptime_seconds = 92U + i;
        assert(starstruck_taskmgr_sample(&state, &info) == 1);
    }
    assert(state.history_count == STARSTRUCK_TASKMGR_HISTORY);
    assert(state.history_next < STARSTRUCK_TASKMGR_HISTORY);
    /* No memory total reads as 0 percent, not a divide by zero. */
    info.memory_total_kib = 0U;
    info.uptime_seconds = 500U;
    assert(starstruck_taskmgr_sample(&state, &info) == 1);
    assert(state.history[(state.history_next + STARSTRUCK_TASKMGR_HISTORY - 1U) %
        STARSTRUCK_TASKMGR_HISTORY] == 0U);
    assert(starstruck_taskmgr_sample(0, &info) == 0);
    assert(starstruck_taskmgr_sample(&state, 0) == 0);
    assert(!starstruck_taskmgr_sample_due(0, 1U));
}

static int row_y(uint32_t row)
{
    return STARSTRUCK_TASKMGR_ROW_Y + (int)row * STARSTRUCK_TASKMGR_ROW_STEP + 4;
}

static void test_clicks_select_and_end(void)
{
    struct starstruck_taskmgr_state state;
    struct starstruck_taskmgr_info info = sample_info();
    uint32_t end_app = 77U;
    int bx = (int)BODY_W - 12 - (int)STARSTRUCK_TASKMGR_BUTTON_WIDTH + 4;
    int by = (int)BODY_H - 12 - (int)STARSTRUCK_TASKMGR_BUTTON_HEIGHT + 4;

    starstruck_taskmgr_init(&state);
    /* End task does nothing until an app is picked. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, bx, by, &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(end_app == 0U);
    /* Rows list open apps in order: Explorer, Terminal, Task Manager. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(1), &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.selected_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(1), &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);
    /* An empty row below the list picks nothing. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(4), &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(state.selected_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, bx, by, &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_END_TASK);
    assert(end_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(state.selected_app == 0U);

    /* A picked app that has since closed cannot be ended again. */
    state.selected_app = STARSTRUCK_DESKTOP_APP_BROWSER;
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, bx, by, &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(end_app == 0U);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, bx, by, 0) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);

    /* Tabs switch; the list and button only answer on the Apps tab. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H,
           STARSTRUCK_TASKMGR_TAB1_X + 4, STARSTRUCK_TASKMGR_TAB_Y + 4, &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.tab == STARSTRUCK_TASKMGR_TAB_PERFORMANCE);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(0), &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H,
           STARSTRUCK_TASKMGR_TAB0_X + 4, STARSTRUCK_TASKMGR_TAB_Y + 4, &end_app) ==
           STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.tab == STARSTRUCK_TASKMGR_TAB_APPS);

    /* Out of range, too small or missing input is ignored. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, -1, 10, &end_app) == 0);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 10, (int)BODY_H, &end_app) == 0);
    assert(starstruck_taskmgr_click(&state, &info, 200U, 100U, 40, row_y(0), &end_app) == 0);
    assert(starstruck_taskmgr_click(0, &info, BODY_W, BODY_H, 40, row_y(0), &end_app) == 0);
    assert(starstruck_taskmgr_click(&state, 0, BODY_W, BODY_H, 40, row_y(0), &end_app) == 0);
}

static void test_scrolling_many_apps(void)
{
    struct starstruck_taskmgr_state state;
    struct starstruck_taskmgr_info info = sample_info();
    uint32_t end_app = 0U, app;
    int up_x = (int)BODY_W - 12 - (int)STARSTRUCK_TASKMGR_SCROLL_WIDTH - 4 -
        (int)STARSTRUCK_TASKMGR_SCROLL_WIDTH + 6;
    int down_x = (int)BODY_W - 12 - (int)STARSTRUCK_TASKMGR_SCROLL_WIDTH + 6;
    int scroll_y = STARSTRUCK_TASKMGR_SCROLL_Y + 6;

    starstruck_taskmgr_init(&state);
    /* With three apps the list fits: the scroll buttons do nothing. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, down_x, scroll_y,
           &end_app) == STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(state.first_row == 0U);

    /* Every app open: more than the six rows that fit. */
    info.open_apps = 0U;
    for (app = 1U; app <= STARSTRUCK_DESKTOP_APP_LAST; ++app)
        info.open_apps |= BIT(app);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, up_x, scroll_y,
           &end_app) == STARSTRUCK_TASKMGR_CLICK_NONE);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, down_x, scroll_y,
           &end_app) == STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.first_row == 1U);
    /* Row 0 is now the second app. */
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(0),
           &end_app) == STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.selected_app == 2U);
    /* Scrolling stops once the last app is on the bottom row. */
    while (starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, down_x, scroll_y,
               &end_app) == STARSTRUCK_TASKMGR_CLICK_REDRAW)
        assert(state.first_row <= STARSTRUCK_DESKTOP_APP_LAST);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(5),
           &end_app) == STARSTRUCK_TASKMGR_CLICK_REDRAW);
    assert(state.selected_app == STARSTRUCK_DESKTOP_APP_LAST);
    assert(starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, up_x, scroll_y,
           &end_app) == STARSTRUCK_TASKMGR_CLICK_REDRAW);

    /* When apps close the list moves back so no rows are left empty. */
    info = sample_info();
    (void)starstruck_taskmgr_click(&state, &info, BODY_W, BODY_H, 40, row_y(0), &end_app);
    assert(state.first_row == 0U);
}

static void test_draw_stays_in_body(void)
{
    struct starstruck_framebuffer_info screen = screen_info();
    struct starstruck_renderer2d renderer;
    struct starstruck_taskmgr_state state;
    struct starstruck_taskmgr_info info = sample_info();
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    uint32_t tab, x, y, i;
    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, screen.byte_size, &screen));
    starstruck_taskmgr_init(&state);
    for (i = 0U; i < 70U; ++i) {
        info.uptime_seconds = i;
        info.memory_used_kib = (uint64_t)(i % 10U) * 200000U;
        (void)starstruck_taskmgr_sample(&state, &info);
    }
    state.selected_app = STARSTRUCK_DESKTOP_APP_FILE_EXPLORER;
    for (tab = 0U; tab < STARSTRUCK_TASKMGR_TAB_COUNT; ++tab) {
        uint32_t drawn = 0U;
        memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
        state.tab = (uint8_t)tab;
        starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &state, &info);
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
    /* Every app open, scrolled, and a first_row left too far: still inside. */
    for (i = 1U; i <= STARSTRUCK_DESKTOP_APP_LAST; ++i)
        info.open_apps |= BIT(i);
    state.tab = STARSTRUCK_TASKMGR_TAB_APPS;
    state.first_row = 200U;
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &state, &info);
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = 0U; x < SCREEN_W; ++x)
            if (pixels[y * SCREEN_W + x] != 0U)
                assert(x >= (uint32_t)BODY_X && x < BODY_X + BODY_W &&
                    y >= (uint32_t)BODY_Y && y < BODY_Y + BODY_H);
    state.first_row = 0U;
    /* No apps open still draws (with a "no apps" line), inside the body. */
    info.open_apps = 0U;
    state.tab = STARSTRUCK_TASKMGR_TAB_APPS;
    starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &state, &info);
    /* Too small a body, or missing input, draws nothing at all. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, 200U, 100U, &state, &info);
    starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, 0, &info);
    starstruck_taskmgr_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &state, 0);
    starstruck_taskmgr_draw(0, BODY_X, BODY_Y, BODY_W, BODY_H, &state, &info);
    for (x = 0U; x < SCREEN_W * SCREEN_H; ++x)
        assert(pixels[x] == 0U);
    free(pixels);
}

int main(void)
{
    test_init_and_names();
    test_sampling_once_a_second();
    test_clicks_select_and_end();
    test_scrolling_many_apps();
    test_draw_stays_in_body();
    puts("x86-64 Task Manager app tests passed");
    return 0;
}
