#include "task_manager_app.h"
#include "desktop_manager.h"
#include "settings_app.h"

/* Colours shared with Settings, the start menu and Explorer. */
#define TASKMGR_INK 0x1B3A52U
#define TASKMGR_MUTED 0x4F6A80U /* as in Settings: readable small text */
#define TASKMGR_ACCENT 0x2F7FC8U
#define TASKMGR_PANE 0xC8E2F0U
#define TASKMGR_FILL 0x3A8EDBU
#define TASKMGR_TRACK 0xD5E6F1U
#define TASKMGR_DISABLED 0xA9BBCAU

static const char *const app_names[STARSTRUCK_DESKTOP_APP_LAST + 1U] = {
    "", "File Explorer", "Browser", "Terminal", "App Store", "Settings",
    "Task Manager", "Calculator", "Notepad"
};

const char *starstruck_taskmgr_app_name(uint32_t app)
{
    return app <= STARSTRUCK_DESKTOP_APP_LAST ? app_names[app] : "";
}

void starstruck_taskmgr_init(struct starstruck_taskmgr_state *state)
{
    uint32_t i;
    if (state == 0)
        return;
    state->tab = STARSTRUCK_TASKMGR_TAB_APPS;
    state->selected_app = 0U;
    state->first_row = 0U;
    state->history_count = 0U;
    state->history_next = 0U;
    for (i = 0U; i < STARSTRUCK_TASKMGR_HISTORY; ++i)
        state->history[i] = 0U;
    state->sampled = 0U;
    state->last_sample_second = 0U;
}

static uint32_t used_percent(const struct starstruck_taskmgr_info *info)
{
    uint64_t used;
    if (info == 0 || info->memory_total_kib == 0U)
        return 0U;
    used = info->memory_used_kib > info->memory_total_kib ?
        info->memory_total_kib : info->memory_used_kib;
    return (uint32_t)((used * 100U + info->memory_total_kib / 2U) /
        info->memory_total_kib);
}

int starstruck_taskmgr_sample_due(
    const struct starstruck_taskmgr_state *state, uint64_t seconds)
{
    return state != 0 &&
        (state->sampled == 0U || state->last_sample_second != seconds);
}

int starstruck_taskmgr_sample(
    struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info)
{
    if (state == 0 || info == 0 ||
        !starstruck_taskmgr_sample_due(state, info->uptime_seconds))
        return 0;
    state->history[state->history_next] = (uint8_t)used_percent(info);
    state->history_next = (uint8_t)((state->history_next + 1U) %
        STARSTRUCK_TASKMGR_HISTORY);
    if (state->history_count < STARSTRUCK_TASKMGR_HISTORY)
        ++state->history_count;
    state->sampled = 1U;
    state->last_sample_second = info->uptime_seconds;
    return 1;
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
                              uint64_t value)
{
    char digits[20];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count != 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    if (capacity != 0U)
        out[length] = '\0';
    return length;
}

static int app_open(const struct starstruck_taskmgr_info *info, uint32_t app)
{
    return app >= 1U && app <= STARSTRUCK_DESKTOP_APP_LAST &&
        (info->open_apps & (1U << (app - 1U))) != 0U;
}

/* The app shown on list row `row`, or 0 when the row is empty. */
static uint32_t app_on_row(const struct starstruck_taskmgr_info *info,
                           uint32_t row)
{
    uint32_t app;
    for (app = 1U; app <= STARSTRUCK_DESKTOP_APP_LAST; ++app) {
        if (!app_open(info, app))
            continue;
        if (row == 0U)
            return app;
        --row;
    }
    return 0U;
}

static uint32_t open_count(const struct starstruck_taskmgr_info *info)
{
    uint32_t app, count = 0U;
    for (app = 1U; app <= STARSTRUCK_DESKTOP_APP_LAST; ++app)
        if (app_open(info, app))
            ++count;
    return count;
}

/* How many list rows fit above the system line and the button. */
static uint32_t visible_rows(uint32_t height)
{
    uint32_t bottom = height - 64U;
    if (bottom <= (uint32_t)STARSTRUCK_TASKMGR_ROW_Y)
        return 0U;
    return (bottom - (uint32_t)STARSTRUCK_TASKMGR_ROW_Y) /
        (uint32_t)STARSTRUCK_TASKMGR_ROW_STEP;
}

/* The furthest the list can scroll, so its last row sits at the bottom. */
static uint32_t max_first_row(const struct starstruck_taskmgr_info *info,
                              uint32_t height)
{
    uint32_t count = open_count(info), rows = visible_rows(height);
    return count > rows ? count - rows : 0U;
}

/* Up (0) or down (1) scroll button, relative to the body. */
static int32_t scroll_x(uint32_t width, uint32_t which)
{
    int32_t down = (int32_t)width - 12 - (int32_t)STARSTRUCK_TASKMGR_SCROLL_WIDTH;
    return which == 0U ? down - 4 - (int32_t)STARSTRUCK_TASKMGR_SCROLL_WIDTH : down;
}

static void draw_scroll_button(struct starstruck_renderer2d *renderer,
                               int32_t x, int32_t y, int down, int enabled)
{
    int32_t i;
    starstruck_renderer2d_round_rect(renderer, x, y, STARSTRUCK_TASKMGR_SCROLL_WIDTH,
        STARSTRUCK_TASKMGR_SCROLL_HEIGHT, 5U, 0xFFFFFFU, enabled ? 235U : 120U);
    /* A small solid arrow, made of shrinking rows. */
    for (i = 0; i < 4; ++i) {
        uint32_t span = (uint32_t)(7 - 2 * i);
        int32_t ay = down ? y + 4 + i : y + 9 - i;
        starstruck_renderer2d_fill(renderer, x + 7 + i, ay, span, 1U,
            enabled ? TASKMGR_ACCENT : TASKMGR_DISABLED);
    }
}

static void button_origin(uint32_t width, uint32_t height, int32_t *x, int32_t *y)
{
    *x = (int32_t)width - 12 - (int32_t)STARSTRUCK_TASKMGR_BUTTON_WIDTH;
    *y = (int32_t)height - 12 - (int32_t)STARSTRUCK_TASKMGR_BUTTON_HEIGHT;
}

static void draw_tab(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     uint32_t width, const char *label, int selected)
{
    if (selected) {
        starstruck_renderer2d_round_rect(renderer, x, y, width,
            STARSTRUCK_TASKMGR_TAB_HEIGHT, 6U, 0xFFFFFFU, 235U);
        starstruck_renderer2d_round_rect(renderer, x + 8,
            y + (int32_t)STARSTRUCK_TASKMGR_TAB_HEIGHT - 4, width - 16U, 2U, 1U,
            TASKMGR_ACCENT, 255U);
    } else {
        starstruck_renderer2d_round_rect(renderer, x, y, width,
            STARSTRUCK_TASKMGR_TAB_HEIGHT, 6U, TASKMGR_PANE, 200U);
    }
    starstruck_renderer2d_text(renderer, x + 10, y + 7, label,
        selected ? TASKMGR_INK : 0x3E6683U, 1U);
}

static void draw_apps(struct starstruck_renderer2d *renderer,
                      int32_t x, int32_t y, uint32_t width, uint32_t height,
                      const struct starstruck_taskmgr_state *state,
                      const struct starstruck_taskmgr_info *info)
{
    char text[80];
    uint32_t length, row, rows = visible_rows(height), shown = 0U, first;
    int32_t status_x = x + (int32_t)width - 150;
    int32_t bx, by;
    int selected_open;

    starstruck_renderer2d_text(renderer, x + 16, y + 42, "App", TASKMGR_MUTED, 1U);
    starstruck_renderer2d_text(renderer, status_x, y + 42, "Status", TASKMGR_MUTED, 1U);
    starstruck_renderer2d_blend(renderer, x + 8, y + 53, width - 16U, 1U,
        0x9FC3DCU, 140U);

    first = state->first_row;
    if (first > max_first_row(info, height))
        first = max_first_row(info, height);
    if (open_count(info) > rows) {
        draw_scroll_button(renderer, x + scroll_x(width, 0U),
            y + STARSTRUCK_TASKMGR_SCROLL_Y, 0, first > 0U);
        draw_scroll_button(renderer, x + scroll_x(width, 1U),
            y + STARSTRUCK_TASKMGR_SCROLL_Y, 1, first < max_first_row(info, height));
    }
    for (row = 0U; row < rows; ++row) {
        uint32_t app = app_on_row(info, first + row);
        int32_t row_y = y + STARSTRUCK_TASKMGR_ROW_Y +
            (int32_t)row * STARSTRUCK_TASKMGR_ROW_STEP;
        const char *status;
        if (app == 0U)
            break;
        ++shown;
        if (app == state->selected_app) {
            starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_TASKMGR_ROW_X,
                row_y, width - 16U, STARSTRUCK_TASKMGR_ROW_HEIGHT, 5U,
                0xFFFFFFU, 235U);
            starstruck_renderer2d_round_rect(renderer, x + 10, row_y + 5, 3U,
                STARSTRUCK_TASKMGR_ROW_HEIGHT - 10U, 1U, TASKMGR_ACCENT, 255U);
        }
        starstruck_renderer2d_text(renderer, x + 16, row_y + 7,
            starstruck_taskmgr_app_name(app), TASKMGR_INK, 1U);
        status = (info->window_visible != 0U && info->active_app == app) ?
            "On screen" : "Open in the background";
        starstruck_renderer2d_text(renderer, status_x, row_y + 7, status,
            TASKMGR_MUTED, 1U);
    }
    if (shown == 0U)
        starstruck_renderer2d_text(renderer, x + 16, y + STARSTRUCK_TASKMGR_ROW_Y + 7,
            "No apps are open.", TASKMGR_MUTED, 1U);

    /* Kernel tasks are listed by count only, and cannot be ended here. */
    length = append_text(text, sizeof(text), 0U, "System tasks: ");
    length = append_number(text, sizeof(text), length,
        (uint64_t)info->tasks_running + info->tasks_ready);
    length = append_text(text, sizeof(text), length, " active - ");
    length = append_number(text, sizeof(text), length, info->tasks_waiting);
    (void)append_text(text, sizeof(text), length, " waiting");
    starstruck_renderer2d_text(renderer, x + 16, y + (int32_t)height - 52, text,
        TASKMGR_INK, 1U);
    starstruck_renderer2d_text(renderer, x + 16, y + (int32_t)height - 38,
        "They keep the PC running. Only apps can be ended.", TASKMGR_MUTED, 1U);

    selected_open = app_open(info, state->selected_app);
    button_origin(width, height, &bx, &by);
    starstruck_renderer2d_round_rect(renderer, x + bx, y + by,
        STARSTRUCK_TASKMGR_BUTTON_WIDTH, STARSTRUCK_TASKMGR_BUTTON_HEIGHT, 6U,
        selected_open ? TASKMGR_FILL : TASKMGR_DISABLED, 255U);
    starstruck_renderer2d_round_rect(renderer, x + bx + 1, y + by + 1,
        STARSTRUCK_TASKMGR_BUTTON_WIDTH - 2U, STARSTRUCK_TASKMGR_BUTTON_HEIGHT / 2U,
        5U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_text(renderer, x + bx + 24, y + by + 8, "End task",
        0xFFFFFFU, 1U);
}

static void draw_performance(struct starstruck_renderer2d *renderer,
                             int32_t x, int32_t y, uint32_t width, uint32_t height,
                             const struct starstruck_taskmgr_state *state,
                             const struct starstruck_taskmgr_info *info)
{
    char text[80];
    uint32_t length, i, graph_width, graph_height, column;
    int32_t gx = x + 8, gy = y + 66;

    starstruck_renderer2d_text(renderer, x + 8, y + 38, "Memory", TASKMGR_INK, 2U);
    length = starstruck_settings_format_mib(info->memory_used_kib, text, sizeof(text));
    length = append_text(text, sizeof(text), length, " of ");
    length += starstruck_settings_format_mib(info->memory_total_kib,
        text + length, (uint32_t)sizeof(text) - length);
    length = append_text(text, sizeof(text), length, " in use - ");
    length = append_number(text, sizeof(text), length, used_percent(info));
    (void)append_text(text, sizeof(text), length, " percent");
    starstruck_renderer2d_text(renderer, x + 92, y + 44, text, TASKMGR_ACCENT, 1U);

    /* The last minute of memory use, newest on the right. */
    graph_width = width - 16U;
    graph_height = height > 66U + 70U ? height - 66U - 70U : 20U;
    column = graph_width / STARSTRUCK_TASKMGR_HISTORY;
    if (column == 0U)
        column = 1U;
    starstruck_renderer2d_round_rect(renderer, gx, gy, graph_width, graph_height,
        6U, TASKMGR_TRACK, 255U);
    for (i = 1U; i < 4U; ++i)
        starstruck_renderer2d_blend(renderer, gx + 4,
            gy + (int32_t)(graph_height * i / 4U), graph_width - 8U, 1U,
            0x9FC3DCU, 120U);
    for (i = 0U; i < state->history_count; ++i) {
        uint32_t index = (state->history_next + STARSTRUCK_TASKMGR_HISTORY -
            state->history_count + i) % STARSTRUCK_TASKMGR_HISTORY;
        uint32_t bar = (uint32_t)state->history[index] * (graph_height - 4U) / 100U;
        int32_t bx = gx + (int32_t)graph_width - 2 -
            (int32_t)((state->history_count - i) * column);
        if (bar == 0U && state->history[index] != 0U)
            bar = 1U;
        if (bar != 0U && bx >= gx + 2)
            starstruck_renderer2d_blend(renderer, bx,
                gy + (int32_t)(graph_height - 2U - bar), column > 1U ? column - 1U : 1U,
                bar, TASKMGR_FILL, 200U);
    }
    starstruck_renderer2d_text(renderer, gx, gy + (int32_t)graph_height + 6,
        "60 seconds ago", TASKMGR_MUTED, 1U);
    /* Right-aligned by its measured width so the word is never cut. */
    starstruck_renderer2d_text(renderer, gx + (int32_t)graph_width -
        (int32_t)starstruck_renderer2d_text_width("Now", 1U) - 2,
        gy + (int32_t)graph_height + 6, "Now", TASKMGR_MUTED, 1U);

    length = append_text(text, sizeof(text), 0U, "Up for ");
    length += starstruck_settings_format_uptime(info->uptime_seconds,
        text + length, (uint32_t)sizeof(text) - length);
    length = append_text(text, sizeof(text), length, "   system tasks ");
    (void)append_number(text, sizeof(text), length, (uint64_t)info->tasks_running +
        info->tasks_ready + info->tasks_waiting);
    starstruck_renderer2d_text(renderer, x + 8, y + (int32_t)height - 36, text,
        TASKMGR_INK, 1U);
    starstruck_renderer2d_text(renderer, x + 8, y + (int32_t)height - 20,
        "CPU use: not measured yet", TASKMGR_MUTED, 1U);
    (void)width;
}

void starstruck_taskmgr_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info)
{
    if (renderer == 0 || state == 0 || info == 0 ||
        width < STARSTRUCK_TASKMGR_MIN_WIDTH || height < STARSTRUCK_TASKMGR_MIN_HEIGHT)
        return;

    draw_tab(renderer, x + STARSTRUCK_TASKMGR_TAB0_X, y + STARSTRUCK_TASKMGR_TAB_Y,
        STARSTRUCK_TASKMGR_TAB0_WIDTH, "Apps",
        state->tab == STARSTRUCK_TASKMGR_TAB_APPS);
    draw_tab(renderer, x + STARSTRUCK_TASKMGR_TAB1_X, y + STARSTRUCK_TASKMGR_TAB_Y,
        STARSTRUCK_TASKMGR_TAB1_WIDTH, "Performance",
        state->tab == STARSTRUCK_TASKMGR_TAB_PERFORMANCE);

    if (state->tab == STARSTRUCK_TASKMGR_TAB_PERFORMANCE)
        draw_performance(renderer, x, y, width, height, state, info);
    else
        draw_apps(renderer, x, y, width, height, state, info);
}

static int inside(int32_t x, int32_t y, int32_t left, int32_t top,
                  uint32_t width, uint32_t height)
{
    return x >= left && y >= top && x < left + (int32_t)width &&
        y < top + (int32_t)height;
}

int starstruck_taskmgr_click(
    struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info,
    uint32_t width, uint32_t height, int32_t x, int32_t y,
    uint32_t *end_app)
{
    int32_t bx, by;
    uint32_t row;

    if (end_app != 0)
        *end_app = 0U;
    if (state == 0 || info == 0 || width < STARSTRUCK_TASKMGR_MIN_WIDTH ||
        height < STARSTRUCK_TASKMGR_MIN_HEIGHT || x < 0 || y < 0 ||
        (uint32_t)x >= width || (uint32_t)y >= height)
        return STARSTRUCK_TASKMGR_CLICK_NONE;

    if (inside(x, y, STARSTRUCK_TASKMGR_TAB0_X, STARSTRUCK_TASKMGR_TAB_Y,
               STARSTRUCK_TASKMGR_TAB0_WIDTH, STARSTRUCK_TASKMGR_TAB_HEIGHT) ||
        inside(x, y, STARSTRUCK_TASKMGR_TAB1_X, STARSTRUCK_TASKMGR_TAB_Y,
               STARSTRUCK_TASKMGR_TAB1_WIDTH, STARSTRUCK_TASKMGR_TAB_HEIGHT)) {
        uint8_t tab = x >= STARSTRUCK_TASKMGR_TAB1_X ?
            (uint8_t)STARSTRUCK_TASKMGR_TAB_PERFORMANCE :
            (uint8_t)STARSTRUCK_TASKMGR_TAB_APPS;
        if (state->tab == tab)
            return STARSTRUCK_TASKMGR_CLICK_NONE;
        state->tab = tab;
        return STARSTRUCK_TASKMGR_CLICK_REDRAW;
    }

    if (state->tab != STARSTRUCK_TASKMGR_TAB_APPS)
        return STARSTRUCK_TASKMGR_CLICK_NONE;

    if (open_count(info) > visible_rows(height)) {
        uint32_t which, limit = max_first_row(info, height);
        if (state->first_row > limit)
            state->first_row = (uint8_t)limit;
        for (which = 0U; which < 2U; ++which) {
            if (inside(x, y, scroll_x(width, which) - 2, STARSTRUCK_TASKMGR_SCROLL_Y - 3,
                       STARSTRUCK_TASKMGR_SCROLL_WIDTH + 4U,
                       STARSTRUCK_TASKMGR_SCROLL_HEIGHT + 6U)) {
                if (which == 0U && state->first_row > 0U)
                    --state->first_row;
                else if (which == 1U && state->first_row < limit)
                    ++state->first_row;
                else
                    return STARSTRUCK_TASKMGR_CLICK_NONE;
                return STARSTRUCK_TASKMGR_CLICK_REDRAW;
            }
        }
    } else {
        state->first_row = 0U;
    }

    button_origin(width, height, &bx, &by);
    if (inside(x, y, bx, by, STARSTRUCK_TASKMGR_BUTTON_WIDTH,
               STARSTRUCK_TASKMGR_BUTTON_HEIGHT)) {
        if (!app_open(info, state->selected_app) || end_app == 0)
            return STARSTRUCK_TASKMGR_CLICK_NONE;
        *end_app = state->selected_app;
        state->selected_app = 0U;
        return STARSTRUCK_TASKMGR_CLICK_END_TASK;
    }

    if (x >= STARSTRUCK_TASKMGR_ROW_X && x < (int32_t)width - 8 &&
        y >= STARSTRUCK_TASKMGR_ROW_Y) {
        uint32_t app;
        row = (uint32_t)(y - STARSTRUCK_TASKMGR_ROW_Y) /
            (uint32_t)STARSTRUCK_TASKMGR_ROW_STEP;
        if (row >= visible_rows(height) ||
            (uint32_t)(y - STARSTRUCK_TASKMGR_ROW_Y) %
                (uint32_t)STARSTRUCK_TASKMGR_ROW_STEP >= STARSTRUCK_TASKMGR_ROW_HEIGHT)
            return STARSTRUCK_TASKMGR_CLICK_NONE;
        app = app_on_row(info, (uint32_t)state->first_row + row);
        if (app == 0U || app == state->selected_app)
            return STARSTRUCK_TASKMGR_CLICK_NONE;
        state->selected_app = (uint8_t)app;
        return STARSTRUCK_TASKMGR_CLICK_REDRAW;
    }
    return STARSTRUCK_TASKMGR_CLICK_NONE;
}
