#include "protection_page.h"
#include "keyboard.h"

/* Same palette as the other Settings pages. */
#define PROTECTION_INK 0x1B3A52U
#define PROTECTION_MUTED 0x4F6A80U
#define PROTECTION_GOOD 0x1E7A4EU
#define PROTECTION_WARN 0x9A5C00U
#define PROTECTION_SWITCH_ON 0x3A8EDBU
#define PROTECTION_SWITCH_OFF 0xA9BBCAU
#define PROTECTION_SWITCH_WIDTH 34U
#define PROTECTION_SWITCH_HEIGHT 16U
#define PROTECTION_LINE 14
#define PROTECTION_TEXT_MAX 256U
#define PROTECTION_MAX_LINES 8U
/* The dialog card: at most this wide, with this padding. */
#define DIALOG_MAX_WIDTH 360U
#define DIALOG_PAD 12
#define DIALOG_CHOICE_HEIGHT 20

static const char status_detail[] =
    "Scans and threat definitions start once its service runs.";
static const char choose_label[] = "Choose how long:";
static const char password_title[] = "Enter your password";
static const char password_cancel[] = "Cancel";
static const char ok_label[] = "OK";
static const char turn_on_label[] = "Turn on";
static const char settings_label[] = "Protection settings";

static uint8_t *storage_of(const struct starstruck_protection_page *page)
{
    return (uint8_t *)(uintptr_t)page->storage;
}

static void text_of(uint32_t kind, uint32_t item, char *out)
{
    (void)starstruck_wraith_text(kind, item, out, PROTECTION_TEXT_MAX);
}

static void copy_text(char *out, size_t capacity, const char *from)
{
    size_t i = 0U;
    while (from[i] != '\0' && i + 1U < capacity) {
        out[i] = from[i];
        ++i;
    }
    out[i] = '\0';
}

static void append_text(char *out, size_t capacity, const char *from)
{
    size_t i = 0U;
    while (out[i] != '\0' && i + 1U < capacity)
        ++i;
    copy_text(out + i, capacity - i, from);
}

static void wipe_password(struct starstruck_protection_page *page)
{
    volatile char *p = page->password;
    uint32_t i;
    for (i = 0U; i < sizeof(page->password); ++i)
        p[i] = 0;
    page->password_length = 0U;
}

/*
 * Break `text` into lines no wider than `max_width`, after a space where it
 * can. Writes where each line starts and how long it is; returns the count.
 */
static uint32_t wrap(const char *text, uint32_t max_width,
                     uint32_t *starts, uint32_t *lengths, uint32_t max_lines)
{
    char line[PROTECTION_TEXT_MAX];
    uint32_t count = 0U, at = 0U;
    while (text[at] != '\0' && count < max_lines) {
        uint32_t out = 0U, space = 0U;
        while (text[at + out] == ' ')
            ++at;
        while (text[at + out] != '\0' && out + 1U < sizeof(line)) {
            line[out] = text[at + out];
            line[out + 1U] = '\0';
            if (out > 0U && starstruck_renderer2d_text_width(line, 1U) > max_width)
                break;
            if (text[at + out] == ' ')
                space = out;
            ++out;
        }
        if (text[at + out] != '\0' && space > 0U)
            out = space;
        if (out == 0U)
            break;
        starts[count] = at;
        lengths[count] = out;
        ++count;
        at += out;
    }
    return count;
}

static void draw_wrapped(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                         const char *text, uint32_t max_width, uint32_t rgb)
{
    uint32_t starts[PROTECTION_MAX_LINES], lengths[PROTECTION_MAX_LINES];
    uint32_t n = wrap(text, max_width, starts, lengths, PROTECTION_MAX_LINES), i;
    char line[PROTECTION_TEXT_MAX];
    for (i = 0U; i < n; ++i) {
        uint32_t j;
        for (j = 0U; j < lengths[i] && j + 1U < sizeof(line); ++j)
            line[j] = text[starts[i] + j];
        line[j] = '\0';
        starstruck_renderer2d_text(renderer, x, y + (int32_t)i * PROTECTION_LINE, line, rgb, 1U);
    }
}

static uint32_t wrapped_lines(const char *text, uint32_t max_width)
{
    uint32_t starts[PROTECTION_MAX_LINES], lengths[PROTECTION_MAX_LINES];
    return wrap(text, max_width, starts, lengths, PROTECTION_MAX_LINES);
}

static int inside(int32_t px, int32_t py, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    return px >= x && py >= y && px < x + (int32_t)w && py < y + (int32_t)h;
}

/* ---- the list ---- */

static uint32_t text_room(uint32_t width)
{
    uint32_t used = PROTECTION_SWITCH_WIDTH + 16U;
    return width > used + 40U ? width - used : 40U;
}

static void standing_text(const struct starstruck_protection_page *page, uint32_t p,
                          uint64_t now, char *out, size_t capacity)
{
    uint64_t left = 0U;
    uint32_t kind = starstruck_wraith_page_standing(storage_of(page), p, now, &left);
    out[0] = '\0';
    if (kind == STARSTRUCK_WRAITH_STANDING_OFF_FOR_SECONDS) {
        uint64_t minutes = (left + 59U) / 60U;
        char digits[24];
        uint32_t n = 0U, i;
        if (minutes == 0U)
            minutes = 1U;
        do {
            digits[n++] = (char)('0' + (minutes % 10U));
            minutes /= 10U;
        } while (minutes != 0U && n < sizeof(digits));
        copy_text(out, capacity, "Off for ");
        for (i = 0U; i < n; ++i) {
            char one[2] = { digits[n - 1U - i], '\0' };
            append_text(out, capacity, one);
        }
        append_text(out, capacity, n == 1U && digits[0] == '1' ?
            " more minute" : " more minutes");
    } else if (kind == STARSTRUCK_WRAITH_STANDING_OFF_UNTIL_RESTART) {
        copy_text(out, capacity, "Off until restart");
    } else if (kind == STARSTRUCK_WRAITH_STANDING_OFF_UNTIL_TURNED_ON) {
        copy_text(out, capacity, "Off until you turn it back on");
    }
}

/* Height of one protection's row: name, description, how it is off. */
static uint32_t row_height(const struct starstruck_protection_page *page, uint32_t width,
                           uint32_t p, uint64_t now)
{
    char text[PROTECTION_TEXT_MAX];
    uint32_t h;
    text_of(STARSTRUCK_WRAITH_TEXT_DESCRIPTION, p, text);
    h = 18U + wrapped_lines(text, text_room(width)) * (uint32_t)PROTECTION_LINE + 10U;
    if (starstruck_wraith_page_standing(storage_of(page), p, now, 0) !=
        STARSTRUCK_WRAITH_STANDING_ON)
        h += (uint32_t)PROTECTION_LINE;
    return h;
}

/* Top of the status card and of each row, before scrolling. */
static int32_t settings_label_y(void)
{
    return STARSTRUCK_PROTECTION_TOP + (int32_t)STARSTRUCK_PROTECTION_CARD_HEIGHT + 12;
}

static int32_t row_y(const struct starstruck_protection_page *page, uint32_t width,
                     uint32_t p, uint64_t now)
{
    int32_t y = settings_label_y() + 22;
    uint32_t i;
    for (i = 0U; i < p && i < STARSTRUCK_PROTECTION_COUNT; ++i)
        y += (int32_t)row_height(page, width, i, now);
    return y;
}

static int32_t max_scroll(const struct starstruck_protection_page *page, uint32_t width,
                          uint32_t height, uint64_t now)
{
    int32_t bottom = row_y(page, width, STARSTRUCK_PROTECTION_COUNT, now) + 4;
    return bottom > (int32_t)height ? bottom - (int32_t)height : 0;
}

static int32_t scroll_of(const struct starstruck_protection_page *page, uint32_t width,
                         uint32_t height, uint64_t now)
{
    int32_t most = max_scroll(page, width, height, now);
    if (page->scroll < 0)
        return 0;
    return page->scroll > most ? most : page->scroll;
}

static int32_t scroll_button_x(uint32_t width, uint32_t which)
{
    int32_t down = (int32_t)width - 6 - (int32_t)STARSTRUCK_PROTECTION_SCROLL_WIDTH;
    return which == 0U ? down - 4 - (int32_t)STARSTRUCK_PROTECTION_SCROLL_WIDTH : down;
}

#define SCROLL_BUTTON_Y 14

static uint32_t button_width(const char *label)
{
    return starstruck_renderer2d_text_width(label, 1U) + 20U;
}

int starstruck_protection_page_switch_rect(uint32_t width, uint32_t height,
                                           const struct starstruck_protection_page *page,
                                           uint32_t protection, uint64_t now,
                                           int32_t *x, int32_t *y)
{
    if (page == 0 || protection >= STARSTRUCK_PROTECTION_COUNT || x == 0 || y == 0)
        return 0;
    *x = (int32_t)width - 6 - (int32_t)PROTECTION_SWITCH_WIDTH;
    *y = row_y(page, width, protection, now) - scroll_of(page, width, height, now);
    return 1;
}

int starstruck_protection_page_turn_on_rect(uint32_t width, uint32_t height,
                                            const struct starstruck_protection_page *page,
                                            uint64_t now, int32_t *x, int32_t *y,
                                            uint32_t *bw)
{
    if (page == 0 || x == 0 || y == 0 || bw == 0 ||
        starstruck_wraith_page_off_mask(storage_of(page), now) == 0U)
        return 0;
    *bw = button_width(turn_on_label);
    *x = (int32_t)width - 10 - (int32_t)*bw;
    *y = STARSTRUCK_PROTECTION_TOP + 13 - scroll_of(page, width, height, now);
    return 1;
}

static void draw_switch(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        int on)
{
    uint32_t knob = PROTECTION_SWITCH_HEIGHT - 4U;
    starstruck_renderer2d_round_rect(renderer, x, y, PROTECTION_SWITCH_WIDTH,
        PROTECTION_SWITCH_HEIGHT, PROTECTION_SWITCH_HEIGHT / 2U,
        on ? PROTECTION_SWITCH_ON : PROTECTION_SWITCH_OFF, 255U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, PROTECTION_SWITCH_WIDTH - 2U,
        PROTECTION_SWITCH_HEIGHT / 2U, PROTECTION_SWITCH_HEIGHT / 4U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_round_rect(renderer,
        on ? x + (int32_t)(PROTECTION_SWITCH_WIDTH - knob) - 2 : x + 2,
        y + 2, knob, knob, knob / 2U, 0xFFFFFFU, 255U);
}

static void draw_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t w, const char *label, uint32_t accent, int primary)
{
    uint32_t text_w = starstruck_renderer2d_text_width(label, 1U);
    starstruck_renderer2d_round_rect(renderer, x, y, w, STARSTRUCK_PROTECTION_BUTTON_HEIGHT,
        6U, primary ? accent : 0xFFFFFFU, primary ? 255U : 235U);
    if (!primary)
        starstruck_renderer2d_blend(renderer, x + 4, y + (int32_t)STARSTRUCK_PROTECTION_BUTTON_HEIGHT - 1,
            w - 8U, 1U, PROTECTION_MUTED, 90U);
    /* Glass gloss on the upper half. */
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, w - 2U,
        STARSTRUCK_PROTECTION_BUTTON_HEIGHT / 2U, 5U, 0xFFFFFFU, primary ? 50U : 0U);
    starstruck_renderer2d_text(renderer, x + (int32_t)(w - text_w) / 2, y + 4, label,
        primary ? 0xFFFFFFU : PROTECTION_INK, 1U);
}

static void draw_scroll_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                               int down, int enabled, uint32_t accent)
{
    int32_t i;
    starstruck_renderer2d_round_rect(renderer, x, y, STARSTRUCK_PROTECTION_SCROLL_WIDTH,
        STARSTRUCK_PROTECTION_SCROLL_HEIGHT, 5U, 0xFFFFFFU, enabled ? 235U : 120U);
    for (i = 0; i < 4; ++i) {
        uint32_t span = (uint32_t)(7 - 2 * i);
        int32_t ay = down ? y + 4 + i : y + 9 - i;
        starstruck_renderer2d_fill(renderer, x + 7 + i, ay, span, 1U,
            enabled ? accent : PROTECTION_SWITCH_OFF);
    }
}

static void card_title(const struct starstruck_protection_page *page, uint32_t mask,
                       char *out, size_t capacity)
{
    uint32_t i, count = 0U, first = 0U;
    (void)page;
    if (mask == 0U) {
        copy_text(out, capacity, "You're protected");
        return;
    }
    for (i = 0U; i < STARSTRUCK_PROTECTION_COUNT; ++i)
        if ((mask & (1U << i)) != 0U) {
            if (count == 0U)
                first = i;
            ++count;
        }
    copy_text(out, capacity, "Needs attention: ");
    if (count == 1U) {
        char name[PROTECTION_TEXT_MAX];
        text_of(STARSTRUCK_WRAITH_TEXT_NAME, first, name);
        append_text(out, capacity, name);
        append_text(out, capacity, " is off");
    } else {
        char digit[2] = { (char)('0' + count), '\0' };
        append_text(out, capacity, digit);
        append_text(out, capacity, " protections are off");
    }
}

static void draw_list(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                      uint32_t width, uint32_t height, uint32_t accent,
                      const struct starstruck_protection_page *page, uint64_t now)
{
    uint32_t mask = starstruck_wraith_page_off_mask(storage_of(page), now);
    int32_t scroll = scroll_of(page, width, height, now);
    int32_t most = max_scroll(page, width, height, now);
    char text[PROTECTION_TEXT_MAX], product[64];
    int32_t card_y = y + STARSTRUCK_PROTECTION_TOP - scroll;
    uint32_t p, room;
    int32_t bx = 0, by = 0;
    uint32_t bw = 0U;

    /* Status card: green when everything is on, amber when not. */
    starstruck_renderer2d_round_rect(renderer, x, card_y, width - 2U,
        STARSTRUCK_PROTECTION_CARD_HEIGHT, 8U, 0xFFFFFFU, 200U);
    starstruck_renderer2d_round_rect(renderer, x, card_y, 5U,
        STARSTRUCK_PROTECTION_CARD_HEIGHT, 2U, mask == 0U ? PROTECTION_GOOD : PROTECTION_WARN, 255U);
    room = width - 24U;
    if (starstruck_protection_page_turn_on_rect(width, height, page, now, &bx, &by, &bw)) {
        room = (uint32_t)(bx - 24);
        draw_button(renderer, x + bx, y + by, bw, turn_on_label, accent, 1);
    }
    card_title(page, mask, text, sizeof(text));
    starstruck_renderer2d_text_fit(renderer, x + 14, card_y + 8, text,
        mask == 0U ? PROTECTION_GOOD : PROTECTION_WARN, 1U, room);
    text_of(STARSTRUCK_WRAITH_TEXT_PRODUCT_NAME, 0U, product);
    copy_text(text, sizeof(text), product);
    append_text(text, sizeof(text), ". ");
    append_text(text, sizeof(text), status_detail);
    starstruck_renderer2d_text_fit(renderer, x + 14, card_y + 26, text,
        PROTECTION_MUTED, 1U, room);

    starstruck_renderer2d_text(renderer, x, y + settings_label_y() - scroll,
        settings_label, accent, 1U);

    for (p = 0U; p < STARSTRUCK_PROTECTION_COUNT; ++p) {
        int32_t ry = y + row_y(page, width, p, now) - scroll;
        uint32_t lines, rh = row_height(page, width, p, now);
        int on = starstruck_wraith_page_standing(storage_of(page), p, now, 0) ==
            STARSTRUCK_WRAITH_STANDING_ON;
        text_of(STARSTRUCK_WRAITH_TEXT_NAME, p, text);
        starstruck_renderer2d_text_fit(renderer, x, ry, text, PROTECTION_INK, 1U,
            text_room(width));
        draw_switch(renderer, x + (int32_t)width - 6 - (int32_t)PROTECTION_SWITCH_WIDTH,
            ry - 2, on);
        text_of(STARSTRUCK_WRAITH_TEXT_DESCRIPTION, p, text);
        draw_wrapped(renderer, x, ry + 18, text, text_room(width), PROTECTION_MUTED);
        lines = wrapped_lines(text, text_room(width));
        if (!on) {
            standing_text(page, p, now, text, sizeof(text));
            starstruck_renderer2d_text_fit(renderer, x,
                ry + 18 + (int32_t)lines * PROTECTION_LINE, text, PROTECTION_WARN, 1U,
                text_room(width));
        }
        if (p + 1U < STARSTRUCK_PROTECTION_COUNT)
            starstruck_renderer2d_blend(renderer, x, ry + (int32_t)rh - 6, width - 6U, 1U,
                PROTECTION_MUTED, 60U);
    }
    (void)most;
}

/* ---- the dialog ---- */

struct dialog_layout {
    int32_t x, y;
    uint32_t width, height;
    uint32_t title_scale;
    int32_t text_y;
    int32_t choices_y;
    uint32_t choice_count;
    uint32_t choices[3];
    int32_t field_y;
    int32_t buttons_y;
    char title[PROTECTION_TEXT_MAX];
    char text[PROTECTION_TEXT_MAX];
    const char *safe_label;
    const char *turn_off_label;
    char keep[32];
    char turn_off[32];
};

static void dialog_texts(const struct starstruck_protection_page *page,
                         struct dialog_layout *d)
{
    char name[PROTECTION_TEXT_MAX];
    text_of(STARSTRUCK_WRAITH_TEXT_NAME, page->protection, name);
    text_of(STARSTRUCK_WRAITH_TEXT_KEEP_BUTTON, 0U, d->keep);
    text_of(STARSTRUCK_WRAITH_TEXT_TURN_OFF_BUTTON, 0U, d->turn_off);
    d->choice_count = 0U;
    d->turn_off_label = 0;
    if (page->stage == STARSTRUCK_PROTECTION_STAGE_WARNING) {
        text_of(STARSTRUCK_WRAITH_TEXT_WARNING_TITLE, page->protection, d->title);
        text_of(STARSTRUCK_WRAITH_TEXT_WARNING_TEXT, page->protection, d->text);
        d->safe_label = d->keep;
        d->turn_off_label = d->turn_off;
        d->choice_count = starstruck_wraith_off_choices(page->protection, d->choices, 3U);
        if (d->choice_count == 1U)
            d->choice_count = 0U;
        if (d->choice_count > 3U)
            d->choice_count = 3U;
    } else if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD) {
        copy_text(d->title, sizeof(d->title), password_title);
        copy_text(d->text, sizeof(d->text), "Type your account password to turn off ");
        append_text(d->text, sizeof(d->text), name);
        append_text(d->text, sizeof(d->text), ".");
        d->safe_label = password_cancel;
        d->turn_off_label = d->turn_off;
    } else {
        d->safe_label = ok_label;
        if (page->message == STARSTRUCK_PROTECTION_MESSAGE_STALE) {
            copy_text(d->title, sizeof(d->title), "Nothing was turned off");
            copy_text(d->text, sizeof(d->text),
                "Your protection settings changed while the warning was open. "
                "Try again if you still want to turn it off.");
        } else {
            copy_text(d->title, sizeof(d->title), name);
            append_text(d->title, sizeof(d->title), " stays on");
            copy_text(d->text, sizeof(d->text),
                page->message == STARSTRUCK_PROTECTION_MESSAGE_WRONG_PASSWORD ?
                "That password isn't right, so nothing was turned off." :
                "StarstruckOS can't check your password yet: it isn't kept anywhere "
                "until the sign-in screen exists. So nothing was turned off.");
        }
    }
}

static void dialog_layout(const struct starstruck_protection_page *page, uint32_t width,
                          uint32_t height, struct dialog_layout *d)
{
    uint32_t inner, h;
    dialog_texts(page, d);
    d->width = width > DIALOG_MAX_WIDTH + 16U ? DIALOG_MAX_WIDTH :
        (width > 120U ? width - 16U : width);
    inner = d->width - 2U * (uint32_t)DIALOG_PAD;
    d->title_scale = starstruck_renderer2d_text_width(d->title, 2U) <= inner ? 2U : 1U;
    h = (uint32_t)DIALOG_PAD + (d->title_scale == 2U ? 24U : 18U) + 4U;
    d->text_y = (int32_t)h;
    h += wrapped_lines(d->text, inner) * (uint32_t)PROTECTION_LINE;
    d->choices_y = (int32_t)h + 6;
    if (d->choice_count != 0U)
        h += 6U + (uint32_t)PROTECTION_LINE + d->choice_count * (uint32_t)DIALOG_CHOICE_HEIGHT;
    d->field_y = (int32_t)h + 8;
    if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD)
        h += 8U + 24U;
    h += 14U;
    d->buttons_y = (int32_t)h;
    h += STARSTRUCK_PROTECTION_BUTTON_HEIGHT + (uint32_t)DIALOG_PAD;
    d->height = h;
    d->x = (int32_t)(width - d->width) / 2;
    d->y = height > h + 8U ? (int32_t)(height - h) / 2 : 4;
    if (d->y > STARSTRUCK_PROTECTION_TOP && height > h + (uint32_t)STARSTRUCK_PROTECTION_TOP)
        d->y = STARSTRUCK_PROTECTION_TOP;
}

int starstruck_protection_page_dialog_rect(uint32_t width, uint32_t height,
                                           const struct starstruck_protection_page *page,
                                           uint32_t button, int32_t *x, int32_t *y,
                                           uint32_t *bw, uint32_t *bh)
{
    struct dialog_layout d;
    uint32_t safe_w, off_w;
    int32_t right;
    if (page == 0 || x == 0 || y == 0 || bw == 0 || bh == 0 ||
        page->stage == STARSTRUCK_PROTECTION_STAGE_LIST)
        return 0;
    dialog_layout(page, width, height, &d);
    safe_w = button_width(d.safe_label);
    off_w = d.turn_off_label != 0 ? button_width(d.turn_off_label) : 0U;
    right = d.x + (int32_t)d.width - DIALOG_PAD;
    *bh = STARSTRUCK_PROTECTION_BUTTON_HEIGHT;
    if (button == STARSTRUCK_PROTECTION_DIALOG_SAFE) {
        /* The safe choice sits on the right, where Enter lands. */
        if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD)
            *x = right - (int32_t)off_w - 8 - (int32_t)safe_w;
        else
            *x = right - (int32_t)safe_w;
        *y = d.y + d.buttons_y;
        *bw = safe_w;
        return 1;
    }
    if (button == STARSTRUCK_PROTECTION_DIALOG_TURN_OFF && d.turn_off_label != 0) {
        if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD)
            *x = right - (int32_t)off_w;
        else
            *x = right - (int32_t)safe_w - 8 - (int32_t)off_w;
        *y = d.y + d.buttons_y;
        *bw = off_w;
        return 1;
    }
    if (button >= STARSTRUCK_PROTECTION_DIALOG_CHOICE_0 &&
        button - STARSTRUCK_PROTECTION_DIALOG_CHOICE_0 < d.choice_count) {
        uint32_t i = button - STARSTRUCK_PROTECTION_DIALOG_CHOICE_0;
        *x = d.x + DIALOG_PAD;
        *y = d.y + d.choices_y + PROTECTION_LINE + (int32_t)(i * (uint32_t)DIALOG_CHOICE_HEIGHT);
        *bw = d.width - 2U * (uint32_t)DIALOG_PAD;
        *bh = (uint32_t)DIALOG_CHOICE_HEIGHT;
        return 1;
    }
    return 0;
}

static void draw_dialog(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t width, uint32_t height, uint32_t accent,
                        const struct starstruck_protection_page *page)
{
    struct dialog_layout d;
    uint32_t inner, i, chosen = 0U;
    int32_t bx, by;
    uint32_t bw, bh;

    dialog_layout(page, width, height, &d);
    inner = d.width - 2U * (uint32_t)DIALOG_PAD;
    /* Dim the page behind, then a light glass card with a soft shadow. */
    starstruck_renderer2d_blend(renderer, x, y, width, height, 0x0A1E30U, 90U);
    starstruck_renderer2d_round_rect(renderer, x + d.x + 3, y + d.y + 4, d.width, d.height,
        10U, 0x0A2440U, 80U);
    starstruck_renderer2d_round_rect(renderer, x + d.x, y + d.y, d.width, d.height, 10U,
        0x9DB6CCU, 255U);
    starstruck_renderer2d_round_rect(renderer, x + d.x + 1, y + d.y + 1, d.width - 2U,
        d.height - 2U, 9U, 0xF7FBFFU, 252U);
    starstruck_renderer2d_text_fit(renderer, x + d.x + DIALOG_PAD, y + d.y + DIALOG_PAD,
        d.title, PROTECTION_INK, d.title_scale, inner);
    draw_wrapped(renderer, x + d.x + DIALOG_PAD, y + d.y + d.text_y, d.text, inner,
        PROTECTION_INK);

    if (d.choice_count != 0U) {
        uint32_t current = 0U;
        (void)starstruck_wraith_page_warning((uint8_t *)(uintptr_t)page->storage, 0, &current);
        starstruck_renderer2d_text(renderer, x + d.x + DIALOG_PAD, y + d.y + d.choices_y,
            choose_label, PROTECTION_MUTED, 1U);
        for (i = 0U; i < d.choice_count; ++i) {
            char label[64];
            int32_t cy;
            if (!starstruck_protection_page_dialog_rect(width, height, page,
                    STARSTRUCK_PROTECTION_DIALOG_CHOICE_0 + i, &bx, &by, &bw, &bh))
                continue;
            cy = y + by + 3;
            chosen = d.choices[i] == current;
            starstruck_renderer2d_round_rect(renderer, x + bx, cy, 14U, 14U, 7U,
                chosen ? accent : PROTECTION_SWITCH_OFF, 255U);
            starstruck_renderer2d_round_rect(renderer, x + bx + 2, cy + 2, 10U, 10U, 5U,
                0xFFFFFFU, 255U);
            if (chosen)
                starstruck_renderer2d_round_rect(renderer, x + bx + 4, cy + 4, 6U, 6U, 3U,
                    accent, 255U);
            text_of(STARSTRUCK_WRAITH_TEXT_OFF_LABEL, d.choices[i], label);
            starstruck_renderer2d_text(renderer, x + bx + 22, cy + 1, label, PROTECTION_INK, 1U);
        }
    }

    if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD) {
        char dots[STARSTRUCK_PROTECTION_PASSWORD_MAX + 2U];
        uint32_t n = page->password_length;
        int32_t fx = x + d.x + DIALOG_PAD, fy = y + d.y + d.field_y;
        starstruck_renderer2d_round_rect(renderer, fx, fy, inner, 24U, 5U, accent, 255U);
        starstruck_renderer2d_round_rect(renderer, fx + 1, fy + 1, inner - 2U, 22U, 4U,
            0xFFFFFFU, 255U);
        /* Never the typed text: one dot per character, then the caret. */
        for (i = 0U; i < n && i < STARSTRUCK_PROTECTION_PASSWORD_MAX; ++i)
            dots[i] = '*';
        dots[i] = '\0';
        starstruck_renderer2d_text_fit(renderer, fx + 8, fy + 6, dots, PROTECTION_INK, 1U,
            inner - 20U);
        starstruck_renderer2d_fill(renderer,
            fx + 9 + (int32_t)starstruck_renderer2d_text_width(dots, 1U), fy + 5, 1U, 14U,
            PROTECTION_INK);
    }

    if (starstruck_protection_page_dialog_rect(width, height, page,
            STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, &bx, &by, &bw, &bh))
        draw_button(renderer, x + bx, y + by, bw, d.turn_off_label, accent,
            page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD);
    if (starstruck_protection_page_dialog_rect(width, height, page,
            STARSTRUCK_PROTECTION_DIALOG_SAFE, &bx, &by, &bw, &bh))
        draw_button(renderer, x + bx, y + by, bw, d.safe_label, accent,
            page->stage != STARSTRUCK_PROTECTION_STAGE_PASSWORD);
}

/* ---- public calls ---- */

void starstruck_protection_page_init(struct starstruck_protection_page *page)
{
    uint32_t i;
    if (page == 0)
        return;
    for (i = 0U; i < STARSTRUCK_WRAITH_PAGE_STORAGE_BYTES / 8U; ++i)
        page->storage[i] = 0U;
    starstruck_wraith_page_init(storage_of(page));
    page->check_password = 0;
    page->scroll = 0;
    page->stage = STARSTRUCK_PROTECTION_STAGE_LIST;
    page->message = STARSTRUCK_PROTECTION_MESSAGE_NONE;
    page->protection = 0U;
    wipe_password(page);
}

void starstruck_protection_page_draw(struct starstruck_renderer2d *renderer,
                                     int32_t x, int32_t y,
                                     uint32_t width, uint32_t height,
                                     uint32_t accent,
                                     const struct starstruck_protection_page *page,
                                     uint64_t now)
{
    uint32_t saved_active;
    int32_t saved_left, saved_top, saved_right, saved_bottom;
    int32_t left, top, right, bottom;
    int32_t scroll, most;

    if (renderer == 0 || page == 0 || width < 120U || height < 80U)
        return;
    scroll = scroll_of(page, width, height, now);
    most = max_scroll(page, width, height, now);
    if (most > 0) {
        draw_scroll_button(renderer, x + scroll_button_x(width, 0U), y + SCROLL_BUTTON_Y,
            0, scroll > 0, accent);
        draw_scroll_button(renderer, x + scroll_button_x(width, 1U), y + SCROLL_BUTTON_Y,
            1, scroll < most, accent);
    }

    /* The list scrolls under the heading: draw it clipped to its area. */
    saved_active = renderer->clip_active;
    saved_left = renderer->clip_left;
    saved_top = renderer->clip_top;
    saved_right = renderer->clip_right;
    saved_bottom = renderer->clip_bottom;
    left = x;
    top = y + STARSTRUCK_PROTECTION_TOP - 4;
    right = x + (int32_t)width;
    bottom = y + (int32_t)height;
    if (saved_active != 0U) {
        if (saved_left > left) left = saved_left;
        if (saved_top > top) top = saved_top;
        if (saved_right < right) right = saved_right;
        if (saved_bottom < bottom) bottom = saved_bottom;
    }
    if (right > left && bottom > top) {
        starstruck_renderer2d_set_clip(renderer, left, top, (uint32_t)(right - left),
            (uint32_t)(bottom - top));
        draw_list(renderer, x, y, width, height, accent, page, now);
    }
    renderer->clip_active = saved_active;
    renderer->clip_left = saved_left;
    renderer->clip_top = saved_top;
    renderer->clip_right = saved_right;
    renderer->clip_bottom = saved_bottom;

    if (page->stage != STARSTRUCK_PROTECTION_STAGE_LIST)
        draw_dialog(renderer, x, y, width, height, accent, page);
}

static void close_dialog(struct starstruck_protection_page *page)
{
    starstruck_wraith_page_keep_on(storage_of(page));
    wipe_password(page);
    page->stage = STARSTRUCK_PROTECTION_STAGE_LIST;
    page->message = STARSTRUCK_PROTECTION_MESSAGE_NONE;
}

static void show_message(struct starstruck_protection_page *page, uint8_t message)
{
    starstruck_wraith_page_keep_on(storage_of(page));
    wipe_password(page);
    page->stage = STARSTRUCK_PROTECTION_STAGE_MESSAGE;
    page->message = message;
}

static void submit_password(struct starstruck_protection_page *page, uint64_t now)
{
    uint32_t verdict = STARSTRUCK_PROTECTION_PASSWORD_CANNOT_CHECK;
    uint32_t result;
    if (page->check_password != 0)
        verdict = page->check_password(page->password, page->password_length);
    wipe_password(page);
    if (verdict != STARSTRUCK_PROTECTION_PASSWORD_RIGHT &&
        verdict != STARSTRUCK_PROTECTION_PASSWORD_WRONG) {
        show_message(page, STARSTRUCK_PROTECTION_MESSAGE_CANNOT_CHECK);
        return;
    }
    result = starstruck_wraith_page_confirm_turn_off(storage_of(page),
        verdict == STARSTRUCK_PROTECTION_PASSWORD_RIGHT ? 1U : 0U, now);
    if (result == STARSTRUCK_WRAITH_OK || result == STARSTRUCK_WRAITH_ERROR_ALREADY_OFF)
        close_dialog(page);
    else if (result == STARSTRUCK_WRAITH_ERROR_PASSWORD_NEEDED)
        show_message(page, STARSTRUCK_PROTECTION_MESSAGE_WRONG_PASSWORD);
    else
        show_message(page, STARSTRUCK_PROTECTION_MESSAGE_STALE);
}

static void ask_turn_off(struct starstruck_protection_page *page, uint32_t p,
                         uint32_t off_for, uint64_t now)
{
    if (starstruck_wraith_page_request_turn_off(storage_of(page), p, off_for, now) ==
        STARSTRUCK_WRAITH_OK) {
        page->protection = (uint8_t)p;
        page->stage = STARSTRUCK_PROTECTION_STAGE_WARNING;
        page->message = STARSTRUCK_PROTECTION_MESSAGE_NONE;
        wipe_password(page);
    }
}

int starstruck_protection_page_click(struct starstruck_protection_page *page,
                                     uint32_t width, uint32_t height,
                                     int32_t x, int32_t y, uint64_t now)
{
    int32_t bx, by;
    uint32_t bw, bh, p;

    if (page == 0 || width < 120U || height < 80U)
        return 0;

    if (page->stage != STARSTRUCK_PROTECTION_STAGE_LIST) {
        /* The open step takes every click; outside its buttons nothing happens. */
        uint32_t button;
        for (button = STARSTRUCK_PROTECTION_DIALOG_SAFE;
             button <= STARSTRUCK_PROTECTION_DIALOG_CHOICE_2; ++button) {
            if (!starstruck_protection_page_dialog_rect(width, height, page, button,
                    &bx, &by, &bw, &bh) || !inside(x, y, bx, by, bw, bh))
                continue;
            if (button == STARSTRUCK_PROTECTION_DIALOG_SAFE) {
                close_dialog(page);
            } else if (button == STARSTRUCK_PROTECTION_DIALOG_TURN_OFF) {
                if (page->stage == STARSTRUCK_PROTECTION_STAGE_WARNING) {
                    page->stage = STARSTRUCK_PROTECTION_STAGE_PASSWORD;
                    wipe_password(page);
                } else {
                    submit_password(page, now);
                }
            } else {
                uint32_t choices[3];
                uint32_t n = starstruck_wraith_off_choices(page->protection, choices, 3U);
                uint32_t i = button - STARSTRUCK_PROTECTION_DIALOG_CHOICE_0;
                if (i < n && i < 3U)
                    ask_turn_off(page, page->protection, choices[i], now);
            }
            return 1;
        }
        return 0;
    }

    if (max_scroll(page, width, height, now) > 0) {
        uint32_t which;
        for (which = 0U; which < 2U; ++which)
            if (inside(x, y, scroll_button_x(width, which) - 2, SCROLL_BUTTON_Y - 3,
                       STARSTRUCK_PROTECTION_SCROLL_WIDTH + 4U,
                       STARSTRUCK_PROTECTION_SCROLL_HEIGHT + 6U)) {
                int32_t before = scroll_of(page, width, height, now), most;
                page->scroll = before + (which == 0U ? -STARSTRUCK_PROTECTION_SCROLL_STEP :
                    STARSTRUCK_PROTECTION_SCROLL_STEP);
                most = max_scroll(page, width, height, now);
                if (page->scroll < 0)
                    page->scroll = 0;
                if (page->scroll > most)
                    page->scroll = most;
                return page->scroll != before;
            }
    }

    /* Rows scroll under the heading: nothing above it can be pressed. */
    if (y < STARSTRUCK_PROTECTION_TOP - 4)
        return 0;

    if (starstruck_protection_page_turn_on_rect(width, height, page, now, &bx, &by, &bw) &&
        inside(x, y, bx, by, bw, STARSTRUCK_PROTECTION_BUTTON_HEIGHT)) {
        /* Turning on never asks (WRAITH_PROTECTIONS.md section 2, rule 1). */
        for (p = 0U; p < STARSTRUCK_PROTECTION_COUNT; ++p)
            (void)starstruck_wraith_page_turn_on(storage_of(page), p, now);
        return 1;
    }

    for (p = 0U; p < STARSTRUCK_PROTECTION_COUNT; ++p) {
        if (!starstruck_protection_page_switch_rect(width, height, page, p, now, &bx, &by) ||
            !inside(x, y, bx - 4, by - 6, PROTECTION_SWITCH_WIDTH + 8U,
                    PROTECTION_SWITCH_HEIGHT + 8U))
            continue;
        if (starstruck_wraith_page_standing(storage_of(page), p, now, 0) ==
            STARSTRUCK_WRAITH_STANDING_ON) {
            uint32_t choices[3];
            if (starstruck_wraith_off_choices(p, choices, 3U) != 0U)
                ask_turn_off(page, p, choices[0], now);
        } else {
            (void)starstruck_wraith_page_turn_on(storage_of(page), p, now);
        }
        return 1;
    }
    return 0;
}

int starstruck_protection_page_key(struct starstruck_protection_page *page,
                                   uint8_t ascii, uint8_t scancode,
                                   uint8_t extended, uint8_t modifiers,
                                   uint64_t now)
{
    const uint8_t ctrl_alt = STARSTRUCK_KEYBOARD_MOD_CTRL | STARSTRUCK_KEYBOARD_MOD_ALT;
    if (page == 0 || page->stage == STARSTRUCK_PROTECTION_STAGE_LIST)
        return 0;
    if (scancode == 0x01U && extended == 0U) {
        close_dialog(page);
        return 1;
    }
    if (scancode == 0x1CU) {
        if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD)
            submit_password(page, now);
        else
            close_dialog(page); /* Keep it on, or OK. */
        return 1;
    }
    if (page->stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD) {
        if (scancode == 0x0EU && extended == 0U) {
            if (page->password_length > 0U) {
                page->password_length--;
                page->password[page->password_length] = '\0';
            }
        } else if (extended == 0U && ascii >= 0x20U && ascii < 0x7FU &&
                   (modifiers & ctrl_alt) == 0U &&
                   page->password_length < STARSTRUCK_PROTECTION_PASSWORD_MAX) {
            page->password[page->password_length++] = (char)ascii;
            page->password[page->password_length] = '\0';
        }
    }
    /* While a step is open, every key stays with it. */
    return 1;
}

void starstruck_protection_page_cancel(struct starstruck_protection_page *page)
{
    if (page != 0 && page->stage != STARSTRUCK_PROTECTION_STAGE_LIST)
        close_dialog(page);
}

int starstruck_protection_page_tick(struct starstruck_protection_page *page, uint64_t now)
{
    if (page == 0)
        return 0;
    return starstruck_wraith_page_tick(storage_of(page), now) != 0U;
}

uint32_t starstruck_protection_page_off_mask(const struct starstruck_protection_page *page,
                                             uint64_t now)
{
    if (page == 0)
        return 0U;
    return starstruck_wraith_page_off_mask(storage_of(page), now);
}
