#include "security_page.h"
#include "updates_page.h"

#define SECURITY_INK 0x1B3A52U
#define SECURITY_MUTED 0x6A8399U
#define SECURITY_ACCENT 0x2F7FC8U
#define SECURITY_PANE 0xEAF3F9U
#define SECURITY_LINE 0xC8DCEAU
#define SECURITY_RED 0xD9534FU
#define SECURITY_AMBER 0xB7791FU
#define SECURITY_GREEN 0x2E8B57U
#define SECURITY_GREY 0xA9BBCAU

static const char *const row_names[STARSTRUCK_SECURITY_PAGE_ROWS] = {
    "Secure Boot",
    "Startup files check",
    "Recovery - Fyxa Sentinel",
    "Last problem",
    "Virus and threat check"
};

static const char *const error_texts[STARSTRUCK_SECURITY_ERROR_COUNT] = {
    "",
    "Something else is running. Try again soon.",
    "Not enough space for a recovery point.",
    "Recovery is not ready on this PC.",
    "The security service is not connected yet."
};

/* One row's state: its word, its line and how it reads. */
struct row_text {
    const char *word;
    const char *line;
    uint32_t tone;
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
                              uint64_t value)
{
    char digits[21];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + (uint32_t)(value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count > 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    out[length] = '\0';
    return length;
}

/* Draw text cut to at most `room` pixels wide. */
static void draw_fit(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     const char *text, uint32_t room, uint32_t color)
{
    starstruck_renderer2d_text_fit(renderer, x, y, text, color, 1U, room);
}

static int area_ok(uint32_t width, uint32_t height)
{
    return width >= STARSTRUCK_SECURITY_PAGE_MIN_WIDTH &&
        height >= STARSTRUCK_SECURITY_PAGE_MIN_HEIGHT;
}

/* What a row says; `line` may point into `buffer` (for times). */
static struct row_text row_state(const struct starstruck_security_view *view,
                                 uint32_t row, char *buffer, uint32_t capacity)
{
    struct row_text t;
    const char *start = 0;
    t.word = "Unknown";
    t.line = "Not reported yet.";
    t.tone = STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN;

    switch (row) {
    case STARSTRUCK_SECURITY_PAGE_SECURE_BOOT:
        if (view->secure_boot == STARSTRUCK_SECURITY_SECURE_BOOT_ON) {
            t.word = "On";
            t.line = "Only signed startup code can run.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_GOOD;
        } else if (view->secure_boot == STARSTRUCK_SECURITY_SECURE_BOOT_OFF) {
            t.word = "Off";
            t.line = "You can turn it on in your PC firmware.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_WARN;
        } else {
            t.line = "The startup loader does not report this yet.";
        }
        break;
    case STARSTRUCK_SECURITY_PAGE_BOOT_CHECK:
        if (view->boot_check == STARSTRUCK_SECURITY_BOOT_CHECK_VERIFIED) {
            t.word = "Checked";
            t.line = "They matched their signature at start.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_GOOD;
        } else if (view->boot_check == STARSTRUCK_SECURITY_BOOT_CHECK_UNVERIFIED) {
            t.word = "Not checked";
            t.line = "This start skipped the signature check.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_WARN;
        }
        break;
    case STARSTRUCK_SECURITY_PAGE_RECOVERY:
        if (view->recovery == STARSTRUCK_SECURITY_RECOVERY_READY) {
            t.word = "Ready";
            t.line = "It can repair this PC if a start fails.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_GOOD;
        } else if (view->recovery == STARSTRUCK_SECURITY_RECOVERY_MISSING) {
            t.word = "Missing";
            t.line = "The recovery system is not installed.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_BAD;
        } else if (view->recovery == STARSTRUCK_SECURITY_RECOVERY_DAMAGED) {
            t.word = "Damaged";
            t.line = "The recovery system failed its check.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_BAD;
        }
        break;
    case STARSTRUCK_SECURITY_PAGE_LAST_PROBLEM:
        switch (view->last_problem) {
        case STARSTRUCK_SECURITY_PROBLEM_NONE:
            t.word = "None";
            t.line = "No crashes or failed starts recorded.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_GOOD;
            break;
        case STARSTRUCK_SECURITY_PROBLEM_CRASH:
            t.word = "Crash";
            start = "The system stopped";
            break;
        case STARSTRUCK_SECURITY_PROBLEM_START_FAILED:
            t.word = "Failed start";
            start = "A start failed";
            break;
        case STARSTRUCK_SECURITY_PROBLEM_UPDATE_UNDONE:
            t.word = "Update undone";
            start = "A bad update was undone";
            break;
        default:
            t.line = "No records read yet.";
            break;
        }
        if (start != 0) {
            uint32_t n = append(buffer, capacity, 0U, start);
            if (view->last_problem_time != 0U) {
                n = append(buffer, capacity, n, " on ");
                n += starstruck_updates_page_format_time(view->last_problem_time,
                    buffer + n, capacity - n);
            }
            (void)append(buffer, capacity, n, ".");
            t.line = buffer;
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_WARN;
        }
        break;
    default:
        if (view->threat_check == STARSTRUCK_SECURITY_THREAT_ON) {
            t.word = "On";
            t.line = "Files are checked on this PC only.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_GOOD;
        } else if (view->threat_check == STARSTRUCK_SECURITY_THREAT_OFF) {
            t.word = "Off";
            t.line = "Files are not being checked.";
            t.tone = STARSTRUCK_SECURITY_PAGE_TONE_WARN;
        } else {
            t.word = "Not built yet";
            t.line = "Planned: it will only scan on this PC.";
        }
        break;
    }
    return t;
}

static uint32_t tone_color(uint32_t tone)
{
    switch (tone) {
    case STARSTRUCK_SECURITY_PAGE_TONE_GOOD: return SECURITY_GREEN;
    case STARSTRUCK_SECURITY_PAGE_TONE_WARN: return SECURITY_AMBER;
    case STARSTRUCK_SECURITY_PAGE_TONE_BAD: return SECURITY_RED;
    default: return SECURITY_GREY;
    }
}

void starstruck_security_page_init(struct starstruck_security_page *page)
{
    if (page != 0)
        clear_bytes(page, (uint32_t)sizeof(*page));
}

int starstruck_security_page_recovery_usable(const struct starstruck_security_page *page)
{
    return page != 0 && page->have_view != 0U &&
        page->view.recovery == STARSTRUCK_SECURITY_RECOVERY_READY;
}

void starstruck_security_page_refresh(struct starstruck_security_page *page,
                                      const struct starstruck_security_backend *backend)
{
    if (page == 0)
        return;
    page->have_view = (uint8_t)(starstruck_security_view(backend, &page->view) != 0);
    if (!starstruck_security_page_recovery_usable(page))
        page->recovery_armed = 0U;
}

uint32_t starstruck_security_page_tone(const struct starstruck_security_page *page,
                                       uint32_t row)
{
    char buffer[64];
    if (page == 0 || page->have_view == 0U || row >= STARSTRUCK_SECURITY_PAGE_ROWS)
        return STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN;
    return row_state(&page->view, row, buffer, sizeof(buffer)).tone;
}

int starstruck_security_page_row_rect(uint32_t width, uint32_t height, uint32_t row,
                                      int32_t *x, int32_t *y, uint32_t *row_width)
{
    if (row >= STARSTRUCK_SECURITY_PAGE_ROWS || !area_ok(width, height))
        return 0;
    if (x != 0)
        *x = 0;
    if (y != 0)
        *y = STARSTRUCK_SECURITY_PAGE_ROW_Y +
            (int32_t)row * STARSTRUCK_SECURITY_PAGE_ROW_STEP;
    if (row_width != 0)
        *row_width = width;
    return 1;
}

int starstruck_security_page_button_rect(const struct starstruck_security_page *page,
                                         uint32_t width, uint32_t height,
                                         uint32_t button, int32_t *x, int32_t *y,
                                         uint32_t *button_width)
{
    if (page == 0 || page->have_view == 0U ||
        button >= STARSTRUCK_SECURITY_PAGE_BUTTONS || !area_ok(width, height))
        return 0;
    if (x != 0)
        *x = (int32_t)(width - STARSTRUCK_SECURITY_PAGE_BUTTON_WIDTH) - 8;
    if (y != 0)
        *y = STARSTRUCK_SECURITY_PAGE_RECOVERY_Y + 4 +
            (int32_t)button * ((int32_t)STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT + 4);
    if (button_width != 0)
        *button_width = STARSTRUCK_SECURITY_PAGE_BUTTON_WIDTH;
    return 1;
}

static void draw_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t width, const char *label, int usable)
{
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT, 6U,
        usable ? SECURITY_ACCENT : SECURITY_LINE, 255U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, width - 2U,
        STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT / 2U, 5U, 0xFFFFFFU,
        usable ? 50U : 90U);
    starstruck_renderer2d_text(renderer,
        x + (int32_t)(width - starstruck_renderer2d_text_width(label, 1U)) / 2, y + 7, label,
        usable ? 0xFFFFFFU : SECURITY_MUTED, 1U);
}

void starstruck_security_page_draw(struct starstruck_renderer2d *renderer,
                                   int32_t x, int32_t y,
                                   uint32_t width, uint32_t height,
                                   const struct starstruck_security_page *page)
{
    char buffer[64], line[64];
    const char *note;
    uint32_t note_color, i, n, room;
    int32_t bx, by;
    uint32_t bw;
    const struct starstruck_security_view *view;

    if (renderer == 0 || page == 0 || !area_ok(width, height))
        return;
    view = &page->view;
    starstruck_renderer2d_text(renderer, x, y + 8, "Security", SECURITY_INK, 2U);

    if (page->recovery_armed != 0U) {
        note = "Press Confirm to restart into recovery.";
        note_color = SECURITY_ACCENT;
    } else if (page->result == STARSTRUCK_SECURITY_PAGE_RESULT_ERROR &&
               page->error < STARSTRUCK_SECURITY_ERROR_COUNT &&
               page->error != STARSTRUCK_SECURITY_OK) {
        note = error_texts[page->error];
        note_color = SECURITY_RED;
    } else if (page->have_view == 0U) {
        note = "The security service is not connected yet.";
        note_color = SECURITY_MUTED;
    } else if (view->sample_data != 0U) {
        note = "Sample data - security service not connected yet";
        note_color = SECURITY_AMBER;
    } else if (page->result == STARSTRUCK_SECURITY_PAGE_RESULT_DONE) {
        note = "Done.";
        note_color = SECURITY_GREEN;
    } else {
        note = "";
        note_color = SECURITY_MUTED;
    }
    draw_fit(renderer, x, y + 30, note, width, note_color);
    if (page->have_view == 0U)
        return;

    /* One row per fact: dot, name, state word on the right, one plain line. */
    for (i = 0U; i < STARSTRUCK_SECURITY_PAGE_ROWS; ++i) {
        int32_t ry, word_x;
        uint32_t rw, color;
        struct row_text t;
        if (!starstruck_security_page_row_rect(width, height, i, 0, &ry, &rw))
            continue;
        t = row_state(view, i, buffer, sizeof(buffer));
        color = tone_color(t.tone);
        starstruck_renderer2d_round_rect(renderer, x, y + ry + 2, 8U, 8U, 4U,
            color, 255U);
        word_x = (int32_t)(rw - starstruck_renderer2d_text_width(t.word, 1U)) - 2;
        draw_fit(renderer, x + 14, y + ry + 2, row_names[i],
            (uint32_t)word_x - 20U, SECURITY_INK);
        starstruck_renderer2d_text(renderer, x + word_x, y + ry + 2, t.word,
            t.tone == STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN ? SECURITY_MUTED : color,
            1U);
        draw_fit(renderer, x + 14, y + ry + 14, t.line, rw - 14U, SECURITY_MUTED);
    }

    /* Recovery points: make one now, or restart into Sentinel to repair. */
    starstruck_renderer2d_round_rect(renderer, x,
        y + STARSTRUCK_SECURITY_PAGE_RECOVERY_Y, width,
        STARSTRUCK_SECURITY_PAGE_RECOVERY_HEIGHT, 8U, SECURITY_PANE, 255U);
    room = width - STARSTRUCK_SECURITY_PAGE_BUTTON_WIDTH - 28U;
    draw_fit(renderer, x + 10, y + STARSTRUCK_SECURITY_PAGE_RECOVERY_Y + 8,
        "Recovery points", room, SECURITY_INK);
    if (view->last_recovery_point_time != 0U) {
        n = append(line, sizeof(line), 0U, "Last one: ");
        (void)starstruck_updates_page_format_time(view->last_recovery_point_time,
            line + n, (uint32_t)sizeof(line) - n);
    } else {
        (void)append(line, sizeof(line), 0U, "None made yet.");
    }
    draw_fit(renderer, x + 10, y + STARSTRUCK_SECURITY_PAGE_RECOVERY_Y + 22, line,
        room, SECURITY_MUTED);
    if (view->recovery_points != 0U) {
        n = append_number(line, sizeof(line), 0U, view->recovery_points);
        (void)append(line, sizeof(line), n, " saved on this PC.");
    } else {
        (void)append(line, sizeof(line), 0U, "Make one before big changes.");
    }
    draw_fit(renderer, x + 10, y + STARSTRUCK_SECURITY_PAGE_RECOVERY_Y + 36, line,
        room, SECURITY_MUTED);
    if (starstruck_security_page_button_rect(page, width, height,
            STARSTRUCK_SECURITY_PAGE_MAKE_POINT, &bx, &by, &bw))
        draw_button(renderer, x + bx, y + by, bw, "Make one", 1);
    if (starstruck_security_page_button_rect(page, width, height,
            STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY, &bx, &by, &bw))
        draw_button(renderer, x + bx, y + by, bw,
            page->recovery_armed != 0U ? "Confirm" : "Open recovery",
            starstruck_security_page_recovery_usable(page));

    /* The privacy promise, said where the owner looks at their protection. */
    if ((uint32_t)STARSTRUCK_SECURITY_PAGE_FOOTER_Y + 10U <= height)
        draw_fit(renderer, x, y + STARSTRUCK_SECURITY_PAGE_FOOTER_Y,
            "Nothing on this page is sent anywhere.", width, SECURITY_MUTED);
}

static int inside(int32_t px, int32_t py, int32_t x, int32_t y,
                  uint32_t w, uint32_t h)
{
    return px >= x && px < x + (int32_t)w && py >= y && py < y + (int32_t)h;
}

static void send(struct starstruck_security_page *page,
                 const struct starstruck_security_backend *backend,
                 uint32_t command)
{
    uint32_t error = starstruck_security_command(backend, command);
    page->result = error == STARSTRUCK_SECURITY_OK ?
        STARSTRUCK_SECURITY_PAGE_RESULT_DONE : STARSTRUCK_SECURITY_PAGE_RESULT_ERROR;
    page->error = (uint8_t)error;
    starstruck_security_page_refresh(page, backend);
}

int starstruck_security_page_click(struct starstruck_security_page *page,
                                   const struct starstruck_security_backend *backend,
                                   uint32_t width, uint32_t height,
                                   int32_t x, int32_t y)
{
    int32_t bx, by;
    uint32_t bw;
    uint8_t was_armed;

    if (page == 0 || page->have_view == 0U)
        return 0;
    was_armed = page->recovery_armed;

    if (starstruck_security_page_button_rect(page, width, height,
            STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY, &bx, &by, &bw) &&
        inside(x, y, bx, by, bw, STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT)) {
        if (!starstruck_security_page_recovery_usable(page))
            return 0;
        if (was_armed == 0U) {
            /* Restarting closes everything: ask once first. */
            page->recovery_armed = 1U;
            page->result = STARSTRUCK_SECURITY_PAGE_RESULT_NONE;
            return 1;
        }
        page->recovery_armed = 0U;
        send(page, backend, STARSTRUCK_SECURITY_RESTART_TO_RECOVERY);
        return 1;
    }
    /* Any other press puts the question away. */
    page->recovery_armed = 0U;

    if (starstruck_security_page_button_rect(page, width, height,
            STARSTRUCK_SECURITY_PAGE_MAKE_POINT, &bx, &by, &bw) &&
        inside(x, y, bx, by, bw, STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT)) {
        send(page, backend, STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT);
        return 1;
    }
    return was_armed != 0U;
}
