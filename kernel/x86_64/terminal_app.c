#include "terminal_app.h"

#define TERMINAL_PANE 0x101C28U
#define TERMINAL_TEXT 0xC9E4F2U
#define TERMINAL_PROMPT 0x7DE0A5U
#define TERMINAL_INPUT 0xFFFFFFU
#define TERMINAL_CURSOR 0x7DE0A5U

uint32_t starstruck_terminal_app_prompt(const char *folder, char *out,
                                        uint32_t capacity)
{
    uint32_t length = 0U;
    if (out == 0 || capacity == 0U)
        return 0U;
    if (folder == 0 || folder[0] == '\0')
        folder = "/";
    while (*folder != '\0' && length + 3U < capacity)
        out[length++] = *folder++;
    if (length + 2U < capacity) {
        out[length++] = ' ';
        out[length++] = '$';
    }
    if (length + 1U < capacity)
        out[length++] = ' ';
    out[length] = '\0';
    return length;
}

uint32_t starstruck_terminal_app_resolve(const char *folder,
                                         const char *typed, uint32_t length,
                                         char *out, uint32_t capacity)
{
    uint32_t used = 0U, i = 0U;

    if (out == 0 || capacity < 2U || (typed == 0 && length != 0U))
        return 0U;
    if (length != 0U && typed[0] == '/') {
        out[used++] = '/';
    } else {
        if (folder == 0 || folder[0] != '/')
            folder = "/";
        while (folder[used] != '\0') {
            if (used + 1U >= capacity)
                return 0U;
            out[used] = folder[used];
            ++used;
        }
        /* "/notes/" counts as "/notes". */
        while (used > 1U && out[used - 1U] == '/')
            --used;
    }
    out[used] = '\0';
    while (i < length) {
        uint32_t start, part;
        while (i < length && typed[i] == '/')
            ++i;
        start = i;
        while (i < length && typed[i] != '/')
            ++i;
        part = i - start;
        if (part == 0U || (part == 1U && typed[start] == '.'))
            continue;
        if (part == 2U && typed[start] == '.' && typed[start + 1U] == '.') {
            while (used > 1U && out[used - 1U] != '/')
                --used;
            if (used > 1U)
                --used;
            out[used] = '\0';
            continue;
        }
        if (used + (used > 1U ? 1U : 0U) + part + 1U > capacity)
            return 0U;
        if (used > 1U)
            out[used++] = '/';
        while (start < i)
            out[used++] = typed[start++];
        out[used] = '\0';
    }
    return used;
}

uint32_t starstruck_terminal_app_rows(uint32_t height)
{
    uint32_t inside = height > 2U * (uint32_t)STARSTRUCK_TERMINAL_APP_INSET + 8U ?
        height - 2U * (uint32_t)STARSTRUCK_TERMINAL_APP_INSET - 8U : 0U;
    return inside / (uint32_t)STARSTRUCK_TERMINAL_APP_LINE_HEIGHT;
}

uint32_t starstruck_terminal_app_columns(uint32_t width)
{
    uint32_t inside = width > 2U * (uint32_t)STARSTRUCK_TERMINAL_APP_INSET + 16U ?
        width - 2U * (uint32_t)STARSTRUCK_TERMINAL_APP_INSET - 16U : 0U;
    return inside / STARSTRUCK_RENDERER2D_MONO_ADVANCE;
}

/* Draw at most `columns` characters of `text`. */
static void draw_cut(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     const char *text, uint32_t columns, uint32_t rgb)
{
    char line[STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY + 1U];
    uint32_t i = 0U;
    while (text[i] != '\0' && i < columns && i < sizeof(line) - 1U) {
        line[i] = text[i];
        ++i;
    }
    line[i] = '\0';
    starstruck_renderer2d_text_mono(renderer, x, y, line, rgb);
}

void starstruck_terminal_app_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_terminal_output *output,
    const char *folder, const char *input)
{
    char prompt[STARSTRUCK_TERMINAL_APP_PROMPT_CAPACITY];
    uint32_t rows = starstruck_terminal_app_rows(height);
    uint32_t columns = starstruck_terminal_app_columns(width);
    uint32_t prompt_length, input_length = 0U, shown_rows, count, i;
    int32_t text_x = x + STARSTRUCK_TERMINAL_APP_INSET + 8;
    int32_t top = y + STARSTRUCK_TERMINAL_APP_INSET + 6;
    int32_t prompt_y;
    const char *visible_input;

    if (renderer == 0 || rows == 0U || columns < 8U)
        return;
    starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_TERMINAL_APP_INSET / 2,
        y + STARSTRUCK_TERMINAL_APP_INSET / 2, width - (uint32_t)STARSTRUCK_TERMINAL_APP_INSET,
        height - (uint32_t)STARSTRUCK_TERMINAL_APP_INSET, 6U, TERMINAL_PANE, 248U);

    /* Past output fills the rows above the prompt, newest lowest. */
    count = output != 0 ? output->count : 0U;
    if (count > STARSTRUCK_TERMINAL_OUTPUT_LINES)
        count = STARSTRUCK_TERMINAL_OUTPUT_LINES;
    shown_rows = count < rows - 1U ? count : rows - 1U;
    for (i = 0U; i < shown_rows; ++i) {
        const char *line = starstruck_terminal_output_line(output,
            (size_t)(count - shown_rows + i));
        if (line != 0)
            draw_cut(renderer, text_x,
                top + (int32_t)i * STARSTRUCK_TERMINAL_APP_LINE_HEIGHT,
                line, columns, TERMINAL_TEXT);
    }

    /* The prompt sits right under the output, like a real terminal. */
    prompt_y = top + (int32_t)shown_rows * STARSTRUCK_TERMINAL_APP_LINE_HEIGHT;
    prompt_length = starstruck_terminal_app_prompt(folder, prompt, sizeof(prompt));
    if (prompt_length + 4U > columns)
        prompt_length = 0U;
    else
        draw_cut(renderer, text_x, prompt_y, prompt, columns, TERMINAL_PROMPT);
    visible_input = input != 0 ? input : "";
    while (visible_input[input_length] != '\0')
        ++input_length;
    /* A long command scrolls sideways so its end and the cursor stay in view. */
    if (prompt_length + input_length + 1U > columns)
        visible_input += prompt_length + input_length + 1U - columns;
    draw_cut(renderer, text_x + (int32_t)(prompt_length * STARSTRUCK_RENDERER2D_MONO_ADVANCE),
        prompt_y, visible_input, columns - prompt_length, TERMINAL_INPUT);
    input_length = 0U;
    while (visible_input[input_length] != '\0')
        ++input_length;
    starstruck_renderer2d_fill(renderer,
        text_x + (int32_t)((prompt_length + input_length) * STARSTRUCK_RENDERER2D_MONO_ADVANCE),
        prompt_y - 1, STARSTRUCK_RENDERER2D_MONO_ADVANCE - 1U, 12U, TERMINAL_CURSOR);
}
