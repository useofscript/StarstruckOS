#include "terminal_output.h"

static void clear_line(char *line)
{
    size_t i;
    for (i = 0U; i < STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY; ++i)
        line[i] = '\0';
}

void starstruck_terminal_output_init(
    struct starstruck_terminal_output *output)
{
    size_t i;
    if (output == 0)
        return;
    output->next = 0U;
    output->count = 0U;
    for (i = 0U; i < STARSTRUCK_TERMINAL_OUTPUT_LINES; ++i)
        clear_line(output->lines[i]);
}

void starstruck_terminal_output_clear(
    struct starstruck_terminal_output *output)
{
    starstruck_terminal_output_init(output);
}

static void push_line(
    struct starstruck_terminal_output *output,
    const char *text,
    size_t length)
{
    char *line = output->lines[output->next];
    size_t i;
    size_t copied = 0U;
    clear_line(line);
    for (i = 0U; i < length &&
            copied < STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY - 1U; ++i) {
        if (text[i] != '\r') {
            unsigned char value = (unsigned char)text[i];
            /* Keep stored lines NUL-terminated and prevent control bytes from
             * truncating or disrupting the framebuffer text renderer. */
            if (value < 0x20U || value == 0x7FU)
                line[copied++] = '?';
            else
                line[copied++] = text[i];
        }
    }
    output->next = (uint8_t)(
        (output->next + 1U) % STARSTRUCK_TERMINAL_OUTPUT_LINES);
    if (output->count < STARSTRUCK_TERMINAL_OUTPUT_LINES)
        ++output->count;
}

int starstruck_terminal_output_write(
    struct starstruck_terminal_output *output,
    const char *text,
    size_t length)
{
    size_t start = 0U;
    size_t i = 0U;
    if (output == 0 || (text == 0 && length != 0U) ||
        length > STARSTRUCK_TERMINAL_OUTPUT_MAX_WRITE ||
        output->next >= STARSTRUCK_TERMINAL_OUTPUT_LINES ||
        output->count > STARSTRUCK_TERMINAL_OUTPUT_LINES)
        return 0;
    if (length == 0U)
        return 1;

    while (i < length) {
        /* Ignore carriage returns so CRLF and lone CR do not become glyphs. */
        if (text[i] == '\r') {
            ++i;
            continue;
        }
        if (text[i] == '\n') {
            push_line(output, text + start, i - start);
            ++i;
            start = i;
            continue;
        }
        if (i - start == STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY - 1U) {
            push_line(
                output, text + start,
                STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY - 1U);
            start = i;
        }
        ++i;
    }
    if (start < length)
        push_line(output, text + start, length - start);
    else if (text[length - 1U] == '\n')
        push_line(output, "", 0U);
    return 1;
}

const char *starstruck_terminal_output_line(
    const struct starstruck_terminal_output *output,
    size_t index)
{
    size_t oldest;
    size_t slot;
    if (output == 0 || output->count > STARSTRUCK_TERMINAL_OUTPUT_LINES ||
        index >= output->count ||
        output->next >= STARSTRUCK_TERMINAL_OUTPUT_LINES)
        return 0;
    oldest = (output->next + STARSTRUCK_TERMINAL_OUTPUT_LINES -
        output->count) % STARSTRUCK_TERMINAL_OUTPUT_LINES;
    slot = (oldest + index) % STARSTRUCK_TERMINAL_OUTPUT_LINES;
    return output->lines[slot];
}
