#include "notepad_app.h"

#define PAD_INK 0x1B3A52U
#define PAD_MUTED 0x6A8399U
#define PAD_ACCENT 0x2F7FC8U
#define PAD_PAPER 0xFBFDFEU
#define PAD_LINE 0xC8DCEAU
#define PAD_RED 0xB43C38U

/* Whether saved notes outlive a restart (set by the kernel from the user
 * data store); kept apart from the note so New and Open do not reset it. */
static uint8_t notepad_keeps_after_restart;

void starstruck_notepad_set_keeps_after_restart(int keeps)
{
    notepad_keeps_after_restart = keeps != 0 ? 1U : 0U;
}

static uint8_t notepad_live_mode;

void starstruck_notepad_set_live_mode(int live)
{
    notepad_live_mode = live != 0 ? 1U : 0U;
}

const char *starstruck_notepad_saved_message(void)
{
    if (notepad_live_mode != 0U)
        return "Saved in memory only: gone at shut down.";
    return notepad_keeps_after_restart != 0U
        ? "Saved."
        : "Saved until restart: no disk to save on.";
}

static void clear_bytes(void *block, uint32_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)block;
    uint32_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static int area_ok(uint32_t width, uint32_t height)
{
    return width >= STARSTRUCK_NOTEPAD_MIN_WIDTH &&
        height >= STARSTRUCK_NOTEPAD_MIN_HEIGHT;
}

void starstruck_notepad_init(struct starstruck_notepad_state *pad)
{
    if (pad != 0)
        clear_bytes(pad, (uint32_t)sizeof(*pad));
}

int starstruck_notepad_load(struct starstruck_notepad_state *pad,
                            const char *path, const char *text, uint32_t length)
{
    uint32_t i, kept = 0U;
    if (pad == 0 || path == 0 || (text == 0 && length != 0U) ||
        length > STARSTRUCK_NOTEPAD_CAPACITY)
        return 0;
    for (i = 0U; path[i] != '\0'; ++i)
        if (i + 1U >= sizeof(pad->path))
            return 0;
    starstruck_notepad_init(pad);
    for (i = 0U; path[i] != '\0'; ++i)
        pad->path[i] = path[i];
    pad->path[i] = '\0';
    /* Keep what Notepad can show and edit: printable text and new lines. */
    for (i = 0U; i < length; ++i) {
        char c = text[i];
        if (c == '\r')
            continue;
        if (c == '\t')
            c = ' ';
        if (c != '\n' && (c < 0x20 || c > 0x7E))
            c = '?';
        pad->text[kept++] = c;
    }
    pad->text[kept] = '\0';
    pad->length = (uint16_t)kept;
    return 1;
}

/* ---- layout of wrapped lines ---- */

uint32_t starstruck_notepad_columns(uint32_t width)
{
    if (width < STARSTRUCK_NOTEPAD_MIN_WIDTH)
        return 0U;
    return (width - 16U - 2U * (uint32_t)STARSTRUCK_NOTEPAD_TEXT_INSET) /
        STARSTRUCK_RENDERER2D_MONO_ADVANCE;
}

static uint32_t text_height(uint32_t height)
{
    return height - (uint32_t)STARSTRUCK_NOTEPAD_TEXT_Y -
        STARSTRUCK_NOTEPAD_STATUS_HEIGHT - 4U;
}

uint32_t starstruck_notepad_rows(uint32_t height)
{
    if (height < STARSTRUCK_NOTEPAD_MIN_HEIGHT)
        return 0U;
    return (text_height(height) - 12U) / STARSTRUCK_NOTEPAD_LINE_HEIGHT;
}

/* Wrapped line and column of the place before character `index`. */
static void position_of(const struct starstruck_notepad_state *pad, uint32_t columns,
                        uint32_t index, uint32_t *line, uint32_t *column)
{
    uint32_t i, r = 0U, c = 0U;
    for (i = 0U; i < index && i < pad->length; ++i) {
        if (pad->text[i] == '\n' || c + 1U >= columns) {
            ++r;
            c = 0U;
        } else {
            ++c;
        }
    }
    *line = r;
    *column = c;
}

void starstruck_notepad_cursor_position(const struct starstruck_notepad_state *pad,
                                        uint32_t columns, uint32_t *line,
                                        uint32_t *column)
{
    uint32_t r = 0U, c = 0U;
    if (pad != 0 && columns != 0U)
        position_of(pad, columns, pad->cursor, &r, &c);
    if (line != 0)
        *line = r;
    if (column != 0)
        *column = c;
}

/* The place on wrapped `line` nearest `column` (its end when it is short). */
static uint32_t index_at(const struct starstruck_notepad_state *pad, uint32_t columns,
                         uint32_t line, uint32_t column)
{
    uint32_t i, r = 0U, c = 0U, best = pad->length;
    int found = 0;
    for (i = 0U; i <= pad->length; ++i) {
        if (r == line) {
            if (c >= column)
                return i;
            best = i;
            found = 1;
        } else if (r > line) {
            break;
        }
        if (i == pad->length)
            break;
        if (pad->text[i] == '\n' || c + 1U >= columns) {
            ++r;
            c = 0U;
        } else {
            ++c;
        }
    }
    return found ? best : pad->length;
}

static void keep_cursor_visible(struct starstruck_notepad_state *pad,
                                uint32_t width, uint32_t height)
{
    uint32_t columns = starstruck_notepad_columns(width);
    uint32_t rows = starstruck_notepad_rows(height);
    uint32_t line, column;
    if (columns == 0U || rows == 0U)
        return;
    position_of(pad, columns, pad->cursor, &line, &column);
    if (line < pad->top_line)
        pad->top_line = (uint16_t)line;
    else if (line >= (uint32_t)pad->top_line + rows)
        pad->top_line = (uint16_t)(line - rows + 1U);
}

/* ---- editing ---- */

static int insert(struct starstruck_notepad_state *pad, char c)
{
    uint32_t i;
    if (pad->length >= STARSTRUCK_NOTEPAD_CAPACITY) {
        pad->status = STARSTRUCK_NOTEPAD_STATUS_FULL;
        return 0;
    }
    for (i = pad->length; i > pad->cursor; --i)
        pad->text[i] = pad->text[i - 1U];
    pad->text[pad->cursor] = c;
    ++pad->length;
    ++pad->cursor;
    pad->text[pad->length] = '\0';
    return 1;
}

static void remove_at(struct starstruck_notepad_state *pad, uint32_t index)
{
    uint32_t i;
    for (i = index; i + 1U < pad->length; ++i)
        pad->text[i] = pad->text[i + 1U];
    --pad->length;
    pad->text[pad->length] = '\0';
}

static void edited(struct starstruck_notepad_state *pad)
{
    pad->dirty = 1U;
    if (pad->status != STARSTRUCK_NOTEPAD_STATUS_FULL)
        pad->status = STARSTRUCK_NOTEPAD_STATUS_NONE;
}

uint32_t starstruck_notepad_type(struct starstruck_notepad_state *pad,
                                 uint32_t width, uint32_t height, char c)
{
    int changed = 0;
    if (pad == 0)
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    if (pad->status == STARSTRUCK_NOTEPAD_STATUS_FULL ||
        pad->status == STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED)
        pad->status = STARSTRUCK_NOTEPAD_STATUS_NONE;
    if (c == '\b') {
        if (pad->cursor == 0U)
            return STARSTRUCK_NOTEPAD_ACTION_NONE;
        --pad->cursor;
        remove_at(pad, pad->cursor);
        changed = 1;
    } else if (c == '\t') {
        /* Four spaces, as far as they fit. */
        uint32_t i;
        for (i = 0U; i < 4U; ++i)
            if (insert(pad, ' '))
                changed = 1;
    } else if (c == '\n' || c == '\r') {
        changed = insert(pad, '\n');
    } else if (c >= 0x20 && c <= 0x7E) {
        changed = insert(pad, c);
    } else {
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    }
    if (changed)
        edited(pad);
    keep_cursor_visible(pad, width, height);
    return STARSTRUCK_NOTEPAD_ACTION_REDRAW;
}

uint32_t starstruck_notepad_move(struct starstruck_notepad_state *pad,
                                 uint32_t width, uint32_t height, uint32_t move)
{
    uint32_t columns = starstruck_notepad_columns(width);
    uint32_t line, column, before;
    if (pad == 0 || columns == 0U)
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    before = pad->cursor;
    position_of(pad, columns, pad->cursor, &line, &column);
    switch (move) {
    case STARSTRUCK_NOTEPAD_MOVE_LEFT:
        if (pad->cursor > 0U)
            --pad->cursor;
        break;
    case STARSTRUCK_NOTEPAD_MOVE_RIGHT:
        if (pad->cursor < pad->length)
            ++pad->cursor;
        break;
    case STARSTRUCK_NOTEPAD_MOVE_UP:
        pad->cursor = line == 0U ? 0U : (uint16_t)index_at(pad, columns, line - 1U, column);
        break;
    case STARSTRUCK_NOTEPAD_MOVE_DOWN:
        pad->cursor = (uint16_t)index_at(pad, columns, line + 1U, column);
        if (pad->cursor < before)
            pad->cursor = (uint16_t)before;
        break;
    case STARSTRUCK_NOTEPAD_MOVE_HOME:
        pad->cursor = (uint16_t)index_at(pad, columns, line, 0U);
        break;
    case STARSTRUCK_NOTEPAD_MOVE_END:
        pad->cursor = (uint16_t)index_at(pad, columns, line, columns);
        break;
    case STARSTRUCK_NOTEPAD_MOVE_DOC_START:
        pad->cursor = 0U;
        break;
    case STARSTRUCK_NOTEPAD_MOVE_DOC_END:
        pad->cursor = pad->length;
        break;
    case STARSTRUCK_NOTEPAD_DELETE_FORWARD:
        if (pad->cursor >= pad->length)
            return STARSTRUCK_NOTEPAD_ACTION_NONE;
        remove_at(pad, pad->cursor);
        edited(pad);
        keep_cursor_visible(pad, width, height);
        return STARSTRUCK_NOTEPAD_ACTION_REDRAW;
    default:
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    }
    keep_cursor_visible(pad, width, height);
    return pad->cursor != before ? STARSTRUCK_NOTEPAD_ACTION_REDRAW
                                 : STARSTRUCK_NOTEPAD_ACTION_NONE;
}

uint32_t starstruck_notepad_new(struct starstruck_notepad_state *pad)
{
    if (pad == 0)
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    /* Unsaved text is only thrown away on a second press. */
    if (pad->dirty && pad->length != 0U &&
        pad->status != STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED) {
        pad->status = STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED;
        return STARSTRUCK_NOTEPAD_ACTION_REDRAW;
    }
    starstruck_notepad_init(pad);
    return STARSTRUCK_NOTEPAD_ACTION_REDRAW;
}

void starstruck_notepad_saved(struct starstruck_notepad_state *pad,
                              const char *path, int ok)
{
    uint32_t i;
    if (pad == 0)
        return;
    if (!ok || path == 0) {
        pad->status = STARSTRUCK_NOTEPAD_STATUS_SAVE_FAILED;
        return;
    }
    for (i = 0U; path[i] != '\0' && i + 1U < sizeof(pad->path); ++i)
        pad->path[i] = path[i];
    pad->path[i] = '\0';
    pad->dirty = 0U;
    pad->status = STARSTRUCK_NOTEPAD_STATUS_SAVED;
}

int starstruck_notepad_button_rect(uint32_t width, uint32_t height, uint32_t button,
                                   int32_t *x, int32_t *y, uint32_t *button_width)
{
    if (!area_ok(width, height) || button >= STARSTRUCK_NOTEPAD_BUTTON_COUNT)
        return 0;
    if (x != 0)
        *x = 8 + (int32_t)(button * (STARSTRUCK_NOTEPAD_BUTTON_WIDTH + 6U));
    if (y != 0)
        *y = STARSTRUCK_NOTEPAD_TOOLBAR_Y;
    if (button_width != 0)
        *button_width = STARSTRUCK_NOTEPAD_BUTTON_WIDTH;
    return 1;
}

uint32_t starstruck_notepad_click(struct starstruck_notepad_state *pad,
                                  uint32_t width, uint32_t height,
                                  int32_t x, int32_t y)
{
    uint32_t button, columns, rows, line, column;
    int32_t tx, ty;
    if (pad == 0 || !area_ok(width, height))
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    for (button = 0U; button < STARSTRUCK_NOTEPAD_BUTTON_COUNT; ++button) {
        int32_t bx, by;
        uint32_t bw;
        (void)starstruck_notepad_button_rect(width, height, button, &bx, &by, &bw);
        if (x >= bx && x < bx + (int32_t)bw && y >= by &&
            y < by + (int32_t)STARSTRUCK_NOTEPAD_BUTTON_HEIGHT) {
            if (button == STARSTRUCK_NOTEPAD_BUTTON_NEW)
                return starstruck_notepad_new(pad);
            return STARSTRUCK_NOTEPAD_ACTION_SAVE;
        }
    }
    /* In the text: put the cursor at the nearest character. */
    columns = starstruck_notepad_columns(width);
    rows = starstruck_notepad_rows(height);
    tx = 8 + STARSTRUCK_NOTEPAD_TEXT_INSET;
    ty = STARSTRUCK_NOTEPAD_TEXT_Y + 6;
    if (x < 8 || x >= (int32_t)width - 8 || y < STARSTRUCK_NOTEPAD_TEXT_Y ||
        y >= STARSTRUCK_NOTEPAD_TEXT_Y + (int32_t)text_height(height))
        return STARSTRUCK_NOTEPAD_ACTION_NONE;
    line = y < ty ? 0U : (uint32_t)(y - ty) / STARSTRUCK_NOTEPAD_LINE_HEIGHT;
    if (line >= rows)
        line = rows - 1U;
    column = x < tx ? 0U : ((uint32_t)(x - tx) + STARSTRUCK_RENDERER2D_MONO_ADVANCE / 2U) /
        STARSTRUCK_RENDERER2D_MONO_ADVANCE;
    pad->cursor = (uint16_t)index_at(pad, columns, pad->top_line + line, column);
    if (pad->status == STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED)
        pad->status = STARSTRUCK_NOTEPAD_STATUS_NONE;
    return STARSTRUCK_NOTEPAD_ACTION_REDRAW;
}

/* ---- drawing ---- */

static uint32_t append(char *out, uint32_t capacity, uint32_t length, const char *text)
{
    uint32_t i;
    for (i = 0U; text[i] != '\0' && length + 1U < capacity; ++i)
        out[length++] = text[i];
    out[length] = '\0';
    return length;
}

static uint32_t append_number(char *out, uint32_t capacity, uint32_t length,
                              uint32_t value)
{
    char digits[12];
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

static void draw_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t width, const char *label, int primary)
{
    uint32_t label_width = starstruck_renderer2d_text_width(label, 1U);
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_NOTEPAD_BUTTON_HEIGHT, 6U, primary ? PAD_ACCENT : 0xDCEBF7U,
        primary ? 235U : 220U);
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_NOTEPAD_BUTTON_HEIGHT / 2U, 6U, 0xFFFFFFU, primary ? 40U : 70U);
    starstruck_renderer2d_text(renderer, x + (int32_t)(width - label_width) / 2, y + 6,
        label, primary ? 0xFFFFFFU : PAD_INK, 1U);
}

static const char *file_name(const struct starstruck_notepad_state *pad)
{
    const char *name = pad->path;
    uint32_t i;
    if (pad->path[0] == '\0')
        return "Untitled";
    for (i = 0U; pad->path[i] != '\0'; ++i)
        if (pad->path[i] == '/')
            name = pad->path + i + 1U;
    return name;
}

void starstruck_notepad_draw(struct starstruck_renderer2d *renderer,
                             int32_t x, int32_t y, uint32_t width, uint32_t height,
                             const struct starstruck_notepad_state *pad)
{
    char line_text[STARSTRUCK_NOTEPAD_CAPACITY + 4U];
    char status[96];
    uint32_t columns, rows, button, line, column, i, r, c, n, count_width;
    uint32_t status_color = PAD_MUTED;
    int32_t bx, by, tx, ty, count_x, sy;
    uint32_t bw, pane_h;
    const char *message = "";

    if (renderer == 0 || pad == 0)
        return;
    if (!area_ok(width, height)) {
        if (width > 16U)
            starstruck_renderer2d_text_fit(renderer, x + 8, y + 8,
                "Make the window bigger", PAD_MUTED, 1U, width - 16U);
        return;
    }
    columns = starstruck_notepad_columns(width);
    rows = starstruck_notepad_rows(height);

    /* Toolbar: New, Save, the file's name and how full it is. */
    for (button = 0U; button < STARSTRUCK_NOTEPAD_BUTTON_COUNT; ++button) {
        (void)starstruck_notepad_button_rect(width, height, button, &bx, &by, &bw);
        draw_button(renderer, x + bx, y + by, bw,
            button == STARSTRUCK_NOTEPAD_BUTTON_NEW ? "New" : "Save",
            button == STARSTRUCK_NOTEPAD_BUTTON_SAVE && pad->dirty);
    }
    n = append_number(status, sizeof(status), 0U, pad->length);
    n = append(status, sizeof(status), n, " / ");
    (void)append_number(status, sizeof(status), n, STARSTRUCK_NOTEPAD_CAPACITY);
    count_width = starstruck_renderer2d_text_width(status, 1U);
    count_x = x + (int32_t)width - 8 - (int32_t)count_width;
    starstruck_renderer2d_text(renderer, count_x, y + STARSTRUCK_NOTEPAD_TOOLBAR_Y + 6,
        status, pad->length >= STARSTRUCK_NOTEPAD_CAPACITY ? PAD_RED : PAD_MUTED, 1U);
    {
        int32_t name_x = x + 8 + 2 * (int32_t)(STARSTRUCK_NOTEPAD_BUTTON_WIDTH + 6U) + 6;
        int32_t room = count_x - 12 - name_x;
        n = append(line_text, sizeof(line_text), 0U, file_name(pad));
        if (pad->dirty)
            (void)append(line_text, sizeof(line_text), n, " *");
        if (room > 20)
            starstruck_renderer2d_text_fit(renderer, name_x,
                y + STARSTRUCK_NOTEPAD_TOOLBAR_Y + 6, line_text, PAD_INK, 1U,
                (uint32_t)room);
    }

    /* The page. */
    pane_h = text_height(height);
    starstruck_renderer2d_round_rect(renderer, x + 8, y + STARSTRUCK_NOTEPAD_TEXT_Y,
        width - 16U, pane_h, 6U, PAD_PAPER, 245U);
    starstruck_renderer2d_fill(renderer, x + 8, y + STARSTRUCK_NOTEPAD_TEXT_Y,
        width - 16U, 1U, PAD_LINE);
    tx = x + 8 + STARSTRUCK_NOTEPAD_TEXT_INSET;
    ty = y + STARSTRUCK_NOTEPAD_TEXT_Y + 6;

    if (pad->length == 0U)
        starstruck_renderer2d_text(renderer, tx + 2, ty, "Start typing...", PAD_LINE, 1U);

    /* Wrapped lines from top_line, one row of the page each. */
    r = 0U;
    c = 0U;
    n = 0U;
    for (i = 0U; i <= pad->length; ++i) {
        int end_of_row = i == pad->length || pad->text[i] == '\n' || c + 1U >= columns;
        if (i < pad->length && pad->text[i] != '\n' && n + 1U < sizeof(line_text))
            line_text[n++] = pad->text[i];
        if (!end_of_row) {
            ++c;
            continue;
        }
        line_text[n] = '\0';
        if (r >= pad->top_line && r < (uint32_t)pad->top_line + rows && n != 0U)
            starstruck_renderer2d_text_mono(renderer, tx,
                ty + (int32_t)((r - pad->top_line) * STARSTRUCK_NOTEPAD_LINE_HEIGHT),
                line_text, PAD_INK);
        ++r;
        c = 0U;
        n = 0U;
        if (r >= (uint32_t)pad->top_line + rows)
            break;
    }

    /* The cursor: a thin bar where the next letter goes. */
    position_of(pad, columns, pad->cursor, &line, &column);
    if (line >= pad->top_line && line < (uint32_t)pad->top_line + rows)
        starstruck_renderer2d_fill(renderer,
            tx + (int32_t)(column * STARSTRUCK_RENDERER2D_MONO_ADVANCE),
            ty - 2 + (int32_t)((line - pad->top_line) * STARSTRUCK_NOTEPAD_LINE_HEIGHT),
            1U, 13U, PAD_ACCENT);

    /* Status bar: where the cursor is, and what happened. */
    sy = y + (int32_t)height - (int32_t)STARSTRUCK_NOTEPAD_STATUS_HEIGHT + 8;
    n = append(status, sizeof(status), 0U, "Ln ");
    n = append_number(status, sizeof(status), n, line + 1U);
    n = append(status, sizeof(status), n, ", Col ");
    (void)append_number(status, sizeof(status), n, column + 1U);
    starstruck_renderer2d_text(renderer, x + 12, sy, status, PAD_MUTED, 1U);

    switch (pad->status) {
    case STARSTRUCK_NOTEPAD_STATUS_SAVED:
        message = starstruck_notepad_saved_message();
        break;
    case STARSTRUCK_NOTEPAD_STATUS_SAVE_FAILED:
        message = "Could not save: there is no room for another file.";
        status_color = PAD_RED;
        break;
    case STARSTRUCK_NOTEPAD_STATUS_FULL:
        message = "A note holds 256 characters for now.";
        status_color = PAD_RED;
        break;
    case STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED:
        message = "Not saved. Press New again to throw it away.";
        status_color = PAD_RED;
        break;
    default:
        message = pad->dirty ? "Not saved. Ctrl+S saves." : "";
        break;
    }
    if (message[0] != '\0') {
        uint32_t room = width - 110U;
        uint32_t mw = starstruck_renderer2d_text_width(message, 1U);
        if (mw > room)
            mw = room;
        starstruck_renderer2d_text_fit(renderer, x + (int32_t)width - 12 - (int32_t)mw,
            sy, message, status_color, 1U, room);
    }
}
