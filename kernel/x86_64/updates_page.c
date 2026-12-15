#include "updates_page.h"
#include "mascot.h"

#define UPDATES_INK 0x1B3A52U
#define UPDATES_MUTED 0x6A8399U
#define UPDATES_ACCENT 0x2F7FC8U
#define UPDATES_PANE 0xEAF3F9U
#define UPDATES_LINE 0xC8DCEAU
#define UPDATES_RED 0xD9534FU
#define UPDATES_AMBER 0xB7791FU
#define UPDATES_GREEN 0x2E8B57U
#define UPDATES_SWITCH_ON 0x3A8EDBU
#define UPDATES_SWITCH_OFF 0xA9BBCAU

static const char *const switch_labels[STARSTRUCK_UPDATES_PAGE_SWITCHES] = {
    "Check for updates automatically",
    "Install updates without asking",
    "Make a recovery point first"
};

static const char *const rollback_reasons[STARSTRUCK_UPDATE_ROLLBACK_COUNT] = {
    "",
    "Only one version is installed.",
    "The previous version is damaged.",
    "The previous version has security holes.",
    "Finish the current update first."
};

static const char *const error_texts[STARSTRUCK_UPDATE_ERROR_COUNT] = {
    "",
    "An update is already running.",
    "No network connection.",
    "Set the clock first.",
    "Nothing is ready to install.",
    "Restart first to finish the last update.",
    "Roll back is not possible right now.",
    "The update service is not connected yet."
};

static void clear_bytes(void *block, uint32_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)block;
    uint32_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static uint32_t append(char *out, uint32_t capacity, uint32_t length,
                       const char *text)
{
    uint32_t i;
    for (i = 0U; text[i] != '\0' && length + 1U < capacity; ++i)
        out[length++] = text[i];
    out[length] = '\0';
    return length;
}

static uint32_t append_number(char *out, uint32_t capacity, uint32_t length,
                              uint64_t value, uint32_t min_digits)
{
    char digits[21];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + (uint32_t)(value % 10U));
        value /= 10U;
    } while ((value != 0U || count < min_digits) && count < sizeof(digits));
    while (count > 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    out[length] = '\0';
    return length;
}

/* Draw text cut to at most `room` pixels wide. */
/*
 * Fyxa with her wrench (Script's pick) peeking up from the bottom right
 * corner, below the roll back row. Her picture is cropped below her hand on
 * her hip and fades out there, so she needs no reflection. Drawn only when
 * there is room; returns how much width she takes from the footer line.
 */
static uint32_t draw_fyxa(struct starstruck_renderer2d *renderer,
                          int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    const struct starstruck_sprite *fyxa = &starstruck_mascot_wrench;
    const uint32_t top = (uint32_t)STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y +
        STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT + 4U;
    const uint32_t bottom_margin = 2U;

    if (height < top + fyxa->height + bottom_margin || width < 240U + fyxa->width)
        return 0U;
    (void)starstruck_sprite_draw(renderer, fyxa,
        x + (int32_t)(width - fyxa->width) - 8,
        y + (int32_t)(height - fyxa->height - bottom_margin));
    return fyxa->width + 16U;
}

static void draw_fit(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     const char *text, uint32_t room, uint32_t color)
{
    starstruck_renderer2d_text_fit(renderer, x, y, text, color, 1U, room);
}

uint32_t starstruck_updates_page_format_time(uint64_t seconds, char *out,
                                             uint32_t capacity)
{
    /* Days since 1970-01-01 to year/month/day (proleptic Gregorian). */
    uint64_t days = seconds / 86400U;
    uint64_t rest = seconds % 86400U;
    uint64_t z = days + 719468U;
    uint64_t era = z / 146097U;
    uint64_t doe = z - era * 146097U;
    uint64_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    uint64_t year = yoe + era * 400U;
    uint64_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    uint64_t mp = (5U * doy + 2U) / 153U;
    uint64_t day = doy - (153U * mp + 2U) / 5U + 1U;
    uint64_t month = mp < 10U ? mp + 3U : mp - 9U;
    uint32_t length;
    if (out == 0 || capacity == 0U)
        return 0U;
    if (month <= 2U)
        ++year;
    length = append_number(out, capacity, 0U, year, 4U);
    length = append(out, capacity, length, "-");
    length = append_number(out, capacity, length, month, 2U);
    length = append(out, capacity, length, "-");
    length = append_number(out, capacity, length, day, 2U);
    length = append(out, capacity, length, " ");
    length = append_number(out, capacity, length, rest / 3600U, 2U);
    length = append(out, capacity, length, ":");
    return append_number(out, capacity, length, (rest % 3600U) / 60U, 2U);
}

void starstruck_updates_page_init(struct starstruck_updates_page *page)
{
    if (page != 0)
        clear_bytes(page, (uint32_t)sizeof(*page));
}

void starstruck_updates_page_refresh(struct starstruck_updates_page *page,
                                     const struct starstruck_update_backend *backend)
{
    if (page == 0)
        return;
    page->have_view = (uint8_t)(starstruck_update_view(backend, &page->view) != 0);
    if (page->have_view == 0U ||
        page->view.rollback != STARSTRUCK_UPDATE_ROLLBACK_AVAILABLE)
        page->rollback_armed = 0U;
}

uint32_t starstruck_updates_page_action(const struct starstruck_updates_page *page)
{
    if (page == 0 || page->have_view == 0U)
        return STARSTRUCK_UPDATE_COMMAND_COUNT;
    switch (page->view.status) {
    case STARSTRUCK_UPDATE_STATUS_RESTART_NEEDED:
        return STARSTRUCK_UPDATE_RESTART_NOW;
    case STARSTRUCK_UPDATE_STATUS_UPDATE_READY:
        return STARSTRUCK_UPDATE_INSTALL_NOW;
    case STARSTRUCK_UPDATE_STATUS_PAUSED:
        return STARSTRUCK_UPDATE_RESUME;
    case STARSTRUCK_UPDATE_STATUS_CLOCK_UNKNOWN:
    case STARSTRUCK_UPDATE_STATUS_UP_TO_DATE:
    case STARSTRUCK_UPDATE_STATUS_CHECKS_OFF:
        return STARSTRUCK_UPDATE_CHECK_NOW;
    default:
        /* WORKING: no button while a check or install runs. */
        return STARSTRUCK_UPDATE_COMMAND_COUNT;
    }
}

static const char *action_label(uint32_t command)
{
    switch (command) {
    case STARSTRUCK_UPDATE_RESTART_NOW: return "Restart now";
    case STARSTRUCK_UPDATE_INSTALL_NOW: return "Install now";
    case STARSTRUCK_UPDATE_RESUME: return "Resume";
    default: return "Check now";
    }
}

static int area_ok(uint32_t width, uint32_t height)
{
    return width >= STARSTRUCK_UPDATES_PAGE_MIN_WIDTH &&
        height >= STARSTRUCK_UPDATES_PAGE_MIN_HEIGHT;
}

int starstruck_updates_page_action_rect(const struct starstruck_updates_page *page,
                                        uint32_t width, uint32_t height,
                                        int32_t *x, int32_t *y, uint32_t *button_width)
{
    uint32_t command = starstruck_updates_page_action(page);
    uint32_t w;
    if (command >= STARSTRUCK_UPDATE_COMMAND_COUNT || !area_ok(width, height))
        return 0;
    w = starstruck_renderer2d_text_width(action_label(command), 1U) + 20U;
    if (x != 0)
        *x = (int32_t)(width - w) - 8;
    if (y != 0)
        *y = STARSTRUCK_UPDATES_PAGE_CARD_Y + 10;
    if (button_width != 0)
        *button_width = w;
    return 1;
}

int starstruck_updates_page_switch_rect(uint32_t width, uint32_t height,
                                        uint32_t which, int32_t *x, int32_t *y,
                                        uint32_t *row_width)
{
    if (which >= STARSTRUCK_UPDATES_PAGE_SWITCHES || !area_ok(width, height))
        return 0;
    if (x != 0)
        *x = 0;
    if (y != 0)
        *y = STARSTRUCK_UPDATES_PAGE_SWITCH_Y +
            (int32_t)which * STARSTRUCK_UPDATES_PAGE_SWITCH_STEP;
    if (row_width != 0)
        *row_width = width;
    return 1;
}

int starstruck_updates_page_rollback_rect(const struct starstruck_updates_page *page,
                                          uint32_t width, uint32_t height,
                                          int32_t *x, int32_t *y,
                                          uint32_t *button_width)
{
    uint32_t w;
    if (page == 0 || page->have_view == 0U || !area_ok(width, height))
        return 0;
    /* "Roll back" and "Confirm" share one width so the button stays put. */
    w = starstruck_renderer2d_text_width("Roll back", 1U);
    if (starstruck_renderer2d_text_width("Confirm", 1U) > w)
        w = starstruck_renderer2d_text_width("Confirm", 1U);
    w += 20U;
    if (x != 0)
        *x = (int32_t)(width - w) - 8;
    if (y != 0)
        *y = STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y + 4;
    if (button_width != 0)
        *button_width = w;
    return 1;
}

static uint8_t switch_value(const struct starstruck_update_view *view, uint32_t which)
{
    if (which == STARSTRUCK_UPDATES_PAGE_AUTO_CHECK)
        return view->auto_check;
    if (which == STARSTRUCK_UPDATES_PAGE_INSTALL_AUTOMATIC)
        return view->install_automatic;
    return view->recovery_point;
}

static void draw_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t width, const char *label, int usable)
{
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT, 6U,
        usable ? UPDATES_ACCENT : UPDATES_LINE, 255U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, width - 2U,
        STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT / 2U, 5U, 0xFFFFFFU,
        usable ? 50U : 90U);
    starstruck_renderer2d_text(renderer,
        x + (int32_t)(width - starstruck_renderer2d_text_width(label, 1U)) / 2, y + 7, label,
        usable ? 0xFFFFFFU : UPDATES_MUTED, 1U);
}

static void draw_switch(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint8_t on)
{
    uint32_t knob = STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT - 4U;
    starstruck_renderer2d_round_rect(renderer, x, y,
        STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH, STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT,
        STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT / 2U,
        on != 0U ? UPDATES_SWITCH_ON : UPDATES_SWITCH_OFF, 255U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1,
        STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH - 2U,
        STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT / 2U,
        STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT / 4U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_round_rect(renderer,
        on != 0U ? x + (int32_t)(STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH - knob) - 2 :
            x + 2, y + 2, knob, knob, knob / 2U, 0xFFFFFFU, 255U);
}

/* "Release 42" */
static uint32_t release_text(char *out, uint32_t capacity, uint32_t length,
                             uint64_t release)
{
    length = append(out, capacity, length, "Release ");
    return append_number(out, capacity, length, release, 1U);
}

static void status_lines(const struct starstruck_update_view *view,
                         char *first, char *second, uint32_t capacity)
{
    uint32_t n;
    first[0] = '\0';
    second[0] = '\0';
    switch (view->status) {
    case STARSTRUCK_UPDATE_STATUS_WORKING:
        (void)append(first, capacity, 0U, "Working on an update...");
        (void)append(second, capacity, 0U, "This can take a few minutes.");
        break;
    case STARSTRUCK_UPDATE_STATUS_RESTART_NEEDED:
        n = release_text(first, capacity, 0U, view->status_release);
        (void)append(first, capacity, n, " is installed");
        (void)append(second, capacity, 0U, "Restart to start using it.");
        break;
    case STARSTRUCK_UPDATE_STATUS_UPDATE_READY:
        n = release_text(first, capacity, 0U, view->status_release);
        (void)append(first, capacity, n, " is ready");
        (void)append(second, capacity, 0U, "It starts at your next restart.");
        break;
    case STARSTRUCK_UPDATE_STATUS_CLOCK_UNKNOWN:
        (void)append(first, capacity, 0U, "The clock is not set");
        (void)append(second, capacity, 0U, "so update times cannot be shown.");
        break;
    case STARSTRUCK_UPDATE_STATUS_PAUSED:
        (void)append(first, capacity, 0U, "Updates are paused");
        n = append(second, capacity, 0U, "Until ");
        (void)starstruck_updates_page_format_time(view->status_time,
            second + n, capacity - n);
        break;
    default:
        (void)append(first, capacity, 0U,
            view->status == STARSTRUCK_UPDATE_STATUS_UP_TO_DATE ?
                "You are up to date" : "Automatic checks are off");
        if (view->status_time == 0U) {
            (void)append(second, capacity, 0U,
                view->status == STARSTRUCK_UPDATE_STATUS_UP_TO_DATE ?
                    "Last checked: not yet" : "Last checked: never");
        } else {
            n = append(second, capacity, 0U, "Last checked ");
            (void)starstruck_updates_page_format_time(view->status_time,
                second + n, capacity - n);
        }
        break;
    }
}

void starstruck_updates_page_draw(struct starstruck_renderer2d *renderer,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height,
                                  const struct starstruck_updates_page *page)
{
    char first[64], second[64];
    const char *note;
    uint32_t note_color, i, n;
    int32_t bx, by;
    uint32_t bw, text_room, fyxa_room;
    const struct starstruck_update_view *view;

    if (renderer == 0 || page == 0 || !area_ok(width, height))
        return;
    view = &page->view;
    fyxa_room = draw_fyxa(renderer, x, y, width, height);
    starstruck_renderer2d_text(renderer, x, y + 8, "Updates", UPDATES_INK, 2U);

    if (page->rollback_armed != 0U) {
        note = "Press Confirm to go back at the next restart.";
        note_color = UPDATES_ACCENT;
    } else if (page->result == STARSTRUCK_UPDATES_PAGE_RESULT_ERROR &&
               page->error < STARSTRUCK_UPDATE_ERROR_COUNT &&
               page->error != STARSTRUCK_UPDATE_OK) {
        note = error_texts[page->error];
        note_color = UPDATES_RED;
    } else if (page->have_view == 0U) {
        note = "The update service is not connected yet.";
        note_color = UPDATES_MUTED;
    } else if (view->sample_data != 0U) {
        note = "Sample data - update service not connected yet";
        note_color = UPDATES_AMBER;
    } else if (page->result == STARSTRUCK_UPDATES_PAGE_RESULT_DONE) {
        note = "Done.";
        note_color = UPDATES_GREEN;
    } else {
        note = "";
        note_color = UPDATES_MUTED;
    }
    draw_fit(renderer, x, y + 30, note, width, note_color);
    if (page->have_view == 0U)
        return;

    /* Status card: what is happening, and the one thing to do about it. */
    starstruck_renderer2d_round_rect(renderer, x, y + STARSTRUCK_UPDATES_PAGE_CARD_Y,
        width, STARSTRUCK_UPDATES_PAGE_CARD_HEIGHT, 8U, UPDATES_PANE, 255U);
    text_room = width - 20U;
    if (starstruck_updates_page_action_rect(page, width, height, &bx, &by, &bw)) {
        text_room = (uint32_t)bx - 20U;
        draw_button(renderer, x + bx, y + by, bw,
            action_label(starstruck_updates_page_action(page)), 1);
    }
    status_lines(view, first, second, sizeof(first));
    draw_fit(renderer, x + 10, y + STARSTRUCK_UPDATES_PAGE_CARD_Y + 9, first,
        text_room, UPDATES_INK);
    draw_fit(renderer, x + 10, y + STARSTRUCK_UPDATES_PAGE_CARD_Y + 23, second,
        text_room, UPDATES_MUTED);

    n = append(first, sizeof(first), 0U, "Version: ");
    if (view->current_release == 0U)
        (void)append(first, sizeof(first), n, "Development build");
    else
        (void)release_text(first, sizeof(first), n, view->current_release);
    draw_fit(renderer, x, y + STARSTRUCK_UPDATES_PAGE_VERSION_Y, first, width,
        UPDATES_MUTED);

    for (i = 0U; i < STARSTRUCK_UPDATES_PAGE_SWITCHES; ++i) {
        int32_t ry;
        uint32_t rw;
        if (!starstruck_updates_page_switch_rect(width, height, i, 0, &ry, &rw))
            continue;
        draw_fit(renderer, x, y + ry + 7, switch_labels[i],
            rw - STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH - 12U, UPDATES_INK);
        draw_switch(renderer,
            x + (int32_t)(rw - STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH) - 8,
            y + ry + 2, switch_value(view, i));
    }

    /* Roll back: offered only when it is safe; otherwise say why not. */
    if (starstruck_updates_page_rollback_rect(page, width, height, &bx, &by, &bw)) {
        int usable = view->rollback == STARSTRUCK_UPDATE_ROLLBACK_AVAILABLE;
        text_room = (uint32_t)bx - 8U;
        draw_fit(renderer, x, y + STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y + 2,
            "Roll back to the previous version", text_room, UPDATES_INK);
        if (usable) {
            n = append(first, sizeof(first), 0U, "Goes back to ");
            n = release_text(first, sizeof(first), n, view->rollback_release);
            (void)append(first, sizeof(first), n, " at restart.");
        } else {
            (void)append(first, sizeof(first), 0U, rollback_reasons[view->rollback]);
        }
        draw_fit(renderer, x, y + STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y + 16, first,
            text_room, UPDATES_MUTED);
        draw_button(renderer, x + bx, y + by, bw,
            page->rollback_armed != 0U ? "Confirm" : "Roll back", usable);
    }

    /* Promise 1 of UPDATE_SETTINGS.md, said where the owner decides. */
    if ((uint32_t)STARSTRUCK_UPDATES_PAGE_FOOTER_Y + 10U <= height)
        draw_fit(renderer, x, y + STARSTRUCK_UPDATES_PAGE_FOOTER_Y,
            view->auto_check != 0U ? "Checks run about once a day." :
                "Checks are off: nothing is sent until you check.",
            width - fyxa_room, UPDATES_MUTED);
}

static int inside(int32_t px, int32_t py, int32_t x, int32_t y,
                  uint32_t w, uint32_t h)
{
    return px >= x && px < x + (int32_t)w && py >= y && py < y + (int32_t)h;
}

static void send(struct starstruck_updates_page *page,
                 const struct starstruck_update_backend *backend,
                 uint32_t command, uint32_t arg)
{
    uint32_t error = starstruck_update_command(backend, command, arg);
    page->result = error == STARSTRUCK_UPDATE_OK ?
        STARSTRUCK_UPDATES_PAGE_RESULT_DONE : STARSTRUCK_UPDATES_PAGE_RESULT_ERROR;
    page->error = (uint8_t)error;
    starstruck_updates_page_refresh(page, backend);
}

int starstruck_updates_page_click(struct starstruck_updates_page *page,
                                  const struct starstruck_update_backend *backend,
                                  uint32_t width, uint32_t height,
                                  int32_t x, int32_t y)
{
    int32_t bx, by;
    uint32_t bw, i;
    uint8_t was_armed;

    if (page == 0 || page->have_view == 0U)
        return 0;
    was_armed = page->rollback_armed;

    if (starstruck_updates_page_rollback_rect(page, width, height, &bx, &by, &bw) &&
        inside(x, y, bx, by, bw, STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT)) {
        if (page->view.rollback != STARSTRUCK_UPDATE_ROLLBACK_AVAILABLE)
            return 0;
        if (was_armed == 0U) {
            /* Ask once before going back (UPDATE_SETTINGS.md). */
            page->rollback_armed = 1U;
            page->result = STARSTRUCK_UPDATES_PAGE_RESULT_NONE;
            return 1;
        }
        page->rollback_armed = 0U;
        send(page, backend, STARSTRUCK_UPDATE_ROLL_BACK, 0U);
        return 1;
    }
    /* Any other press puts the question away. */
    page->rollback_armed = 0U;

    if (starstruck_updates_page_action_rect(page, width, height, &bx, &by, &bw) &&
        inside(x, y, bx, by, bw, STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT)) {
        send(page, backend, starstruck_updates_page_action(page), 0U);
        return 1;
    }
    for (i = 0U; i < STARSTRUCK_UPDATES_PAGE_SWITCHES; ++i) {
        int32_t ry;
        uint32_t rw;
        static const uint32_t commands[STARSTRUCK_UPDATES_PAGE_SWITCHES] = {
            STARSTRUCK_UPDATE_SET_AUTO_CHECK,
            STARSTRUCK_UPDATE_SET_INSTALL_AUTOMATIC,
            STARSTRUCK_UPDATE_SET_RECOVERY_POINT
        };
        if (!starstruck_updates_page_switch_rect(width, height, i, 0, &ry, &rw))
            continue;
        if (!inside(x, y, 0, ry, rw, STARSTRUCK_UPDATES_PAGE_SWITCH_ROW_HEIGHT))
            continue;
        send(page, backend, commands[i],
            switch_value(&page->view, i) != 0U ? 0U : 1U);
        return 1;
    }
    return was_armed != 0U;
}
