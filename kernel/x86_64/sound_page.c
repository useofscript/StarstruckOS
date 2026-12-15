#include "sound_page.h"

#define SOUND_INK 0x1B3A52U
#define SOUND_MUTED 0x6A8399U
#define SOUND_ACCENT 0x2F7FC8U
#define SOUND_PANE 0xEAF3F9U
#define SOUND_LINE 0xC8DCEAU
#define SOUND_RED 0xD9534FU
#define SOUND_AMBER 0xB7791FU
#define SOUND_GREEN 0x2E8B57U

static const char *const button_labels[STARSTRUCK_SOUND_PAGE_BUTTONS] = {
    "MAKE DEFAULT", "TURN OFF", "RESTART"
};

/* Zero a block without memset (the kernel is freestanding). */
static void clear_bytes(void *block, uint32_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)block;
    uint32_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static uint32_t text_length(const char *text)
{
    uint32_t length = 0U;
    while (text[length] != '\0')
        ++length;
    return length;
}

static uint32_t append(char *out, uint32_t capacity, uint32_t length,
                       const char *text, uint32_t limit)
{
    uint32_t i;
    for (i = 0U; text[i] != '\0' && i < limit && length + 1U < capacity; ++i)
        out[length++] = text[i];
    out[length] = '\0';
    return length;
}

static uint32_t append_number(char *out, uint32_t capacity, uint32_t length,
                              uint32_t value)
{
    char digits[11];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count > 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    out[length] = '\0';
    return length;
}

void starstruck_sound_page_init(struct starstruck_sound_page *page)
{
    if (page != 0)
        clear_bytes(page, (uint32_t)sizeof(*page));
}

static const struct starstruck_audio_device *find_device(
    const struct starstruck_sound_page *page, uint32_t id, uint32_t *direction)
{
    uint32_t d, i;
    if (page->have_snapshot == 0U || id == 0U)
        return 0;
    for (d = 0U; d < STARSTRUCK_AUDIO_DIRECTIONS; ++d)
        for (i = 0U; i < page->snapshot.count[d] &&
                     i < STARSTRUCK_AUDIO_MAX_DEVICES; ++i)
            if (page->snapshot.devices[d][i].id == id) {
                if (direction != 0)
                    *direction = d;
                return &page->snapshot.devices[d][i];
            }
    return 0;
}

const struct starstruck_audio_device *starstruck_sound_page_selected(
    const struct starstruck_sound_page *page, uint32_t *direction)
{
    if (page == 0)
        return 0;
    return find_device(page, page->selected_id, direction);
}

void starstruck_sound_page_refresh(struct starstruck_sound_page *page,
                                   const struct starstruck_audio_backend *backend)
{
    const struct starstruck_audio_device *device;
    if (page == 0)
        return;
    page->have_snapshot = 0U;
    page->have_driver = 0U;
    clear_bytes(&page->snapshot, (uint32_t)sizeof(page->snapshot));
    if (!starstruck_audio_snapshot(backend, &page->snapshot))
        return;
    page->have_snapshot = 1U;
    if (find_device(page, page->selected_id, 0) == 0) {
        device = starstruck_audio_default_device(&page->snapshot,
            STARSTRUCK_AUDIO_OUTPUT);
        if (device == 0 && page->snapshot.count[STARSTRUCK_AUDIO_OUTPUT] != 0U)
            device = &page->snapshot.devices[STARSTRUCK_AUDIO_OUTPUT][0];
        page->selected_id = device != 0 ? device->id : 0U;
    }
    clear_bytes(&page->driver, (uint32_t)sizeof(page->driver));
    if (page->selected_id != 0U &&
        starstruck_audio_driver_info(backend, page->selected_id, &page->driver))
        page->have_driver = 1U;
}

/* How many device rows fit above the driver box. */
static int32_t list_bottom(uint32_t height)
{
    return (int32_t)height - STARSTRUCK_SOUND_PAGE_DETAILS_FROM_BOTTOM - 4;
}

int starstruck_sound_page_row_rect(const struct starstruck_sound_page *page,
                                   uint32_t width, uint32_t height,
                                   uint32_t direction, uint32_t index,
                                   int32_t *x, int32_t *y,
                                   uint32_t *row_width)
{
    int32_t row_y;
    if (page == 0 || page->have_snapshot == 0U ||
        direction >= STARSTRUCK_AUDIO_DIRECTIONS ||
        index >= page->snapshot.count[direction] ||
        index >= STARSTRUCK_AUDIO_MAX_DEVICES ||
        width < STARSTRUCK_SOUND_PAGE_MIN_WIDTH ||
        height < STARSTRUCK_SOUND_PAGE_MIN_HEIGHT)
        return 0;
    /* OUTPUT label, its rows, then INPUT label and its rows. */
    row_y = STARSTRUCK_SOUND_PAGE_LIST_Y + STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT;
    if (direction == STARSTRUCK_AUDIO_INPUT) {
        uint32_t outputs = page->snapshot.count[STARSTRUCK_AUDIO_OUTPUT];
        if (outputs > STARSTRUCK_AUDIO_MAX_DEVICES)
            outputs = STARSTRUCK_AUDIO_MAX_DEVICES;
        row_y += (int32_t)outputs * STARSTRUCK_SOUND_PAGE_ROW_STEP + 2 +
            STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT;
    }
    row_y += (int32_t)index * STARSTRUCK_SOUND_PAGE_ROW_STEP;
    if (row_y + (int32_t)STARSTRUCK_SOUND_PAGE_ROW_HEIGHT > list_bottom(height))
        return 0;
    if (x != 0)
        *x = 0;
    if (y != 0)
        *y = row_y;
    if (row_width != 0)
        *row_width = width;
    return 1;
}

int starstruck_sound_page_button_rect(uint32_t width, uint32_t height,
                                      uint32_t button, int32_t *x, int32_t *y,
                                      uint32_t *button_width)
{
    uint32_t i;
    int32_t left = 0;
    if (button >= STARSTRUCK_SOUND_PAGE_BUTTONS ||
        width < STARSTRUCK_SOUND_PAGE_MIN_WIDTH ||
        height < STARSTRUCK_SOUND_PAGE_MIN_HEIGHT)
        return 0;
    for (i = 0U; i < button; ++i)
        left += (int32_t)(text_length(button_labels[i]) * 6U + 20U) +
            STARSTRUCK_SOUND_PAGE_BUTTON_GAP;
    if (x != 0)
        *x = left;
    if (y != 0)
        *y = (int32_t)height - STARSTRUCK_SOUND_PAGE_BUTTONS_FROM_BOTTOM;
    if (button_width != 0)
        *button_width = text_length(button_labels[button]) * 6U + 20U;
    return 1;
}

/* Whether a button does anything for the picked device right now. */
static int button_usable(const struct starstruck_sound_page *page, uint32_t button)
{
    const struct starstruck_audio_device *device =
        starstruck_sound_page_selected(page, 0);
    if (device == 0)
        return 0;
    switch (button) {
    case STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT:
        return device->is_default == 0U && device->enabled != 0U;
    case STARSTRUCK_SOUND_PAGE_TURN_OFF_ON:
        /* The default device stays on; pick another default first. */
        return device->is_default == 0U;
    case STARSTRUCK_SOUND_PAGE_RESTART:
        return device->enabled != 0U;
    default:
        return 0;
    }
}

static void draw_row(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     uint32_t width, const struct starstruck_audio_device *device,
                     int selected)
{
    char name[STARSTRUCK_AUDIO_NAME_MAX];
    uint32_t room, tag_width = 0U;
    const char *tag = 0;
    uint32_t tag_color = SOUND_ACCENT;

    if (selected) {
        starstruck_renderer2d_round_rect(renderer, x, y, width,
            STARSTRUCK_SOUND_PAGE_ROW_HEIGHT, 5U, 0xFFFFFFU, 235U);
        starstruck_renderer2d_round_rect(renderer, x + 2, y + 3, 3U,
            STARSTRUCK_SOUND_PAGE_ROW_HEIGHT - 6U, 1U, SOUND_ACCENT, 255U);
    }
    if (device->is_default != 0U) {
        tag = "DEFAULT";
    } else if (device->enabled == 0U) {
        tag = "OFF";
        tag_color = SOUND_MUTED;
    }
    if (tag != 0) {
        tag_width = text_length(tag) * 6U + 10U;
        starstruck_renderer2d_round_rect(renderer,
            x + (int32_t)width - (int32_t)tag_width - 4, y + 2, tag_width,
            STARSTRUCK_SOUND_PAGE_ROW_HEIGHT - 4U, 5U, tag_color, 40U);
        starstruck_renderer2d_text(renderer,
            x + (int32_t)width - (int32_t)tag_width + 1, y + 4, tag,
            tag_color, 1U);
    }
    /* Long names are cut to fit before the tag. */
    room = width > tag_width + 24U ? (width - tag_width - 24U) / 6U : 0U;
    (void)append(name, sizeof(name), 0U, device->name, room);
    starstruck_renderer2d_text(renderer, x + 10, y + 4, name,
        device->enabled != 0U ? SOUND_INK : SOUND_MUTED, 1U);
}

static void draw_driver(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t width, const struct starstruck_sound_page *page)
{
    char line[64];
    uint32_t length;
    const struct starstruck_audio_driver_info *d = &page->driver;
    const char *status = "WORKING";
    uint32_t status_color = SOUND_GREEN;

    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_SOUND_PAGE_DETAILS_HEIGHT, 6U, SOUND_PANE, 255U);
    if (page->have_driver == 0U) {
        starstruck_renderer2d_text(renderer, x + 8, y + 11,
            "NO DRIVER DETAILS FOR THIS DEVICE.", SOUND_MUTED, 1U);
        return;
    }
    starstruck_renderer2d_text(renderer, x + 8, y + 5, "DRIVER", SOUND_MUTED, 1U);
    length = append(line, sizeof(line), 0U, d->driver, STARSTRUCK_AUDIO_NAME_MAX);
    length = append(line, sizeof(line), length, " ", 1U);
    length = append(line, sizeof(line), length, d->version, sizeof(d->version));
    if (d->bus[0] != '\0') {
        length = append(line, sizeof(line), length, " ON ", 4U);
        length = append(line, sizeof(line), length, d->bus, sizeof(d->bus));
    }
    /* Cut the line to fit the box. */
    if (width < 64U)
        line[0] = '\0';
    else if (length > (width - 64U) / 6U)
        line[(width - 64U) / 6U] = '\0';
    starstruck_renderer2d_text(renderer, x + 56, y + 5, line, SOUND_INK, 1U);

    starstruck_renderer2d_text(renderer, x + 8, y + 18, "FORMAT", SOUND_MUTED, 1U);
    length = append_number(line, sizeof(line), 0U, d->sample_rate);
    length = append(line, sizeof(line), length, " HZ ", 4U);
    length = append_number(line, sizeof(line), length, d->bits);
    (void)append(line, sizeof(line), length, " BIT", 4U);
    starstruck_renderer2d_text(renderer, x + 56, y + 18, line, SOUND_INK, 1U);
    if (d->status == STARSTRUCK_AUDIO_DRIVER_NOT_STARTED) {
        status = "NOT STARTED";
        status_color = SOUND_MUTED;
    } else if (d->status == STARSTRUCK_AUDIO_DRIVER_FAILED) {
        status = d->reason[0] != '\0' ? d->reason : "FAILED";
        status_color = SOUND_RED;
    }
    if (width >= 56U + 18U * 6U + 16U + text_length(status) * 6U) {
        int32_t sx = x + (int32_t)width - 8 - (int32_t)(text_length(status) * 6U);
        starstruck_renderer2d_text(renderer, sx - 48, y + 18, "STATUS",
            SOUND_MUTED, 1U);
        starstruck_renderer2d_text(renderer, sx, y + 18, status, status_color, 1U);
    }
}

void starstruck_sound_page_draw(struct starstruck_renderer2d *renderer,
                                int32_t x, int32_t y,
                                uint32_t width, uint32_t height,
                                const struct starstruck_sound_page *page)
{
    uint32_t d, i, b;
    const struct starstruck_audio_device *selected;
    const char *note;
    uint32_t note_color;

    if (renderer == 0 || page == 0 || width < STARSTRUCK_SOUND_PAGE_MIN_WIDTH ||
        height < STARSTRUCK_SOUND_PAGE_MIN_HEIGHT)
        return;
    starstruck_renderer2d_text(renderer, x, y + 8, "SOUND", SOUND_INK, 2U);
    if (page->result == STARSTRUCK_SOUND_PAGE_RESULT_REFUSED) {
        note = "COULD NOT CHANGE THIS.";
        note_color = SOUND_RED;
    } else if (page->have_snapshot == 0U) {
        note = "NO SOUND DEVICES FOUND.";
        note_color = SOUND_MUTED;
    } else if (page->snapshot.sample_data != 0U) {
        note = "SAMPLE DEVICES - NO SOUND DRIVER YET";
        note_color = SOUND_AMBER;
    } else if (page->result == STARSTRUCK_SOUND_PAGE_RESULT_DONE) {
        note = "DONE.";
        note_color = SOUND_GREEN;
    } else {
        note = "PICK A DEVICE TO SEE ITS DRIVER.";
        note_color = SOUND_ACCENT;
    }
    starstruck_renderer2d_text(renderer, x, y + 30, note, note_color, 1U);
    if (page->have_snapshot == 0U)
        return;

    for (d = 0U; d < STARSTRUCK_AUDIO_DIRECTIONS; ++d) {
        int32_t label_y = STARSTRUCK_SOUND_PAGE_LIST_Y;
        if (d == STARSTRUCK_AUDIO_INPUT) {
            uint32_t outputs = page->snapshot.count[STARSTRUCK_AUDIO_OUTPUT];
            if (outputs > STARSTRUCK_AUDIO_MAX_DEVICES)
                outputs = STARSTRUCK_AUDIO_MAX_DEVICES;
            label_y += STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT +
                (int32_t)outputs * STARSTRUCK_SOUND_PAGE_ROW_STEP + 2;
        }
        if (label_y + STARSTRUCK_SOUND_PAGE_LABEL_HEIGHT <= list_bottom(height))
            starstruck_renderer2d_text(renderer, x, y + label_y + 2,
                d == STARSTRUCK_AUDIO_OUTPUT ? "OUTPUT - WHERE SOUND PLAYS" :
                    "INPUT - MICROPHONES", SOUND_MUTED, 1U);
        for (i = 0U; i < page->snapshot.count[d] &&
                     i < STARSTRUCK_AUDIO_MAX_DEVICES; ++i) {
            int32_t rx, ry;
            uint32_t rw;
            const struct starstruck_audio_device *device =
                &page->snapshot.devices[d][i];
            if (!starstruck_sound_page_row_rect(page, width, height, d, i,
                    &rx, &ry, &rw))
                continue;
            draw_row(renderer, x + rx, y + ry, rw, device,
                device->id == page->selected_id);
        }
    }

    selected = starstruck_sound_page_selected(page, 0);
    if (selected == 0)
        return;
    draw_driver(renderer, x,
        y + (int32_t)height - STARSTRUCK_SOUND_PAGE_DETAILS_FROM_BOTTOM,
        width, page);
    for (b = 0U; b < STARSTRUCK_SOUND_PAGE_BUTTONS; ++b) {
        int32_t bx, by;
        uint32_t bw;
        int usable = button_usable(page, b);
        const char *label = button_labels[b];
        if (b == STARSTRUCK_SOUND_PAGE_TURN_OFF_ON && selected->enabled == 0U)
            label = "TURN ON";
        if (!starstruck_sound_page_button_rect(width, height, b, &bx, &by, &bw))
            continue;
        starstruck_renderer2d_round_rect(renderer, x + bx, y + by, bw,
            STARSTRUCK_SOUND_PAGE_BUTTON_HEIGHT, 6U,
            usable ? SOUND_ACCENT : SOUND_LINE, 255U);
        starstruck_renderer2d_round_rect(renderer, x + bx + 1, y + by + 1,
            bw - 2U, STARSTRUCK_SOUND_PAGE_BUTTON_HEIGHT / 2U, 5U,
            0xFFFFFFU, usable ? 50U : 90U);
        starstruck_renderer2d_text(renderer,
            x + bx + (int32_t)(bw - text_length(label) * 6U) / 2, y + by + 7,
            label, usable ? 0xFFFFFFU : SOUND_MUTED, 1U);
    }
}

int starstruck_sound_page_click(struct starstruck_sound_page *page,
                                const struct starstruck_audio_backend *backend,
                                uint32_t width, uint32_t height,
                                int32_t x, int32_t y)
{
    uint32_t d, i, b, direction = 0U;
    const struct starstruck_audio_device *selected;
    int ok;

    if (page == 0 || page->have_snapshot == 0U)
        return 0;
    for (d = 0U; d < STARSTRUCK_AUDIO_DIRECTIONS; ++d)
        for (i = 0U; i < page->snapshot.count[d] &&
                     i < STARSTRUCK_AUDIO_MAX_DEVICES; ++i) {
            int32_t rx, ry;
            uint32_t rw;
            if (!starstruck_sound_page_row_rect(page, width, height, d, i,
                    &rx, &ry, &rw))
                continue;
            if (x >= rx && x < rx + (int32_t)rw && y >= ry &&
                y < ry + (int32_t)STARSTRUCK_SOUND_PAGE_ROW_HEIGHT) {
                uint32_t id = page->snapshot.devices[d][i].id;
                if (id == page->selected_id)
                    return 0;
                page->selected_id = id;
                page->result = STARSTRUCK_SOUND_PAGE_RESULT_NONE;
                starstruck_sound_page_refresh(page, backend);
                return 1;
            }
        }

    selected = starstruck_sound_page_selected(page, &direction);
    if (selected == 0)
        return 0;
    for (b = 0U; b < STARSTRUCK_SOUND_PAGE_BUTTONS; ++b) {
        int32_t bx, by;
        uint32_t bw;
        if (!starstruck_sound_page_button_rect(width, height, b, &bx, &by, &bw))
            continue;
        if (x < bx || x >= bx + (int32_t)bw || y < by ||
            y >= by + (int32_t)STARSTRUCK_SOUND_PAGE_BUTTON_HEIGHT)
            continue;
        if (!button_usable(page, b))
            return 0;
        switch (b) {
        case STARSTRUCK_SOUND_PAGE_MAKE_DEFAULT:
            ok = starstruck_audio_set_default(backend, direction, selected->id);
            break;
        case STARSTRUCK_SOUND_PAGE_TURN_OFF_ON:
            ok = starstruck_audio_set_enabled(backend, selected->id,
                selected->enabled == 0U ? 1U : 0U);
            break;
        default:
            ok = starstruck_audio_restart_driver(backend, selected->id);
            break;
        }
        page->result = ok ? STARSTRUCK_SOUND_PAGE_RESULT_DONE :
            STARSTRUCK_SOUND_PAGE_RESULT_REFUSED;
        starstruck_sound_page_refresh(page, backend);
        return 1;
    }
    return 0;
}
