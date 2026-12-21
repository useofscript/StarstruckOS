#ifndef STARSTRUCK_X86_64_TERMINAL_OUTPUT_H
#define STARSTRUCK_X86_64_TERMINAL_OUTPUT_H

#include <stddef.h>
#include <stdint.h>

/* 16 lines of 64 bytes: enough to fill the default Terminal window. */
#define STARSTRUCK_TERMINAL_OUTPUT_LINES 16U
#define STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY 64U
#define STARSTRUCK_TERMINAL_OUTPUT_MAX_WRITE 4096U

struct starstruck_terminal_output {
    char lines[STARSTRUCK_TERMINAL_OUTPUT_LINES]
        [STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY];
    uint8_t next;
    uint8_t count;
    uint8_t current_length;
    uint8_t line_active;
};

void starstruck_terminal_output_init(
    struct starstruck_terminal_output *output);
void starstruck_terminal_output_clear(
    struct starstruck_terminal_output *output);
int starstruck_terminal_output_write(
    struct starstruck_terminal_output *output,
    const char *text,
    size_t length);
const char *starstruck_terminal_output_line(
    const struct starstruck_terminal_output *output,
    size_t index);

#endif
