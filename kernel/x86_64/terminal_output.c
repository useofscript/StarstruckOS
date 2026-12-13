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
    output->current_length = 0U;
    output->line_active = 0U;
    for (i = 0U; i < STARSTRUCK_TERMINAL_OUTPUT_LINES; ++i)
        clear_line(output->lines[i]);
}

void starstruck_terminal_output_clear(
    struct starstruck_terminal_output *output)
{
    starstruck_terminal_output_init(output);
}

static void begin_line(struct starstruck_terminal_output *output)
{
    clear_line(output->lines[output->next]);
    output->next = (uint8_t)(
        (output->next + 1U) % STARSTRUCK_TERMINAL_OUTPUT_LINES);
    if (output->count < STARSTRUCK_TERMINAL_OUTPUT_LINES)
        ++output->count;
    output->current_length = 0U;
    output->line_active = 1U;
}

static char *current_line(struct starstruck_terminal_output *output)
{
    size_t slot = (output->next + STARSTRUCK_TERMINAL_OUTPUT_LINES - 1U) %
        STARSTRUCK_TERMINAL_OUTPUT_LINES;
    return output->lines[slot];
}

static void append_character(
    struct starstruck_terminal_output *output,
    char character)
{
    char *line;
    if (output->line_active == 0U)
        begin_line(output);
    if (output->current_length >=
            STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY - 1U) {
        output->line_active = 0U;
        output->current_length = 0U;
        begin_line(output);
    }
    line = current_line(output);
    line[output->current_length++] = character;
    line[output->current_length] = '\0';
}

static void finish_line(struct starstruck_terminal_output *output)
{
    if (output->line_active == 0U)
        begin_line(output);
    output->line_active = 0U;
    output->current_length = 0U;
}

static void erase_character(struct starstruck_terminal_output *output)
{
    char *line;
    if (output->line_active == 0U || output->current_length == 0U)
        return;
    line = current_line(output);
    --output->current_length;
    line[output->current_length] = '\0';
}

int starstruck_terminal_output_write(
    struct starstruck_terminal_output *output,
    const char *text,
    size_t length)
{
    size_t i;
    if (output == 0 || (text == 0 && length != 0U) ||
        length > STARSTRUCK_TERMINAL_OUTPUT_MAX_WRITE ||
        output->next >= STARSTRUCK_TERMINAL_OUTPUT_LINES ||
        output->count > STARSTRUCK_TERMINAL_OUTPUT_LINES ||
        output->line_active > 1U ||
        output->current_length >= STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY ||
        (output->line_active != 0U && output->count == 0U) ||
        (output->line_active == 0U && output->current_length != 0U))
        return 0;
    if (length == 0U)
        return 1;

    for (i = 0U; i < length; ++i) {
        unsigned char value = (unsigned char)text[i];
        if (value == (unsigned char)'\r')
            continue;
        if (value == (unsigned char)'\n') {
            finish_line(output);
        } else if (value == (unsigned char)'\b') {
            erase_character(output);
        } else if (value == (unsigned char)'\t') {
            size_t column = output->line_active != 0U ?
                output->current_length : 0U;
            size_t spaces = 4U - (column % 4U);
            while (spaces > 0U) {
                append_character(output, ' ');
                --spaces;
            }
        } else if (value < 0x20U || value == 0x7FU) {
            append_character(output, '?');
        } else {
            append_character(output, text[i]);
        }
    }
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
