#ifndef STARSTRUCK_X86_64_TERMINAL_APP_H
#define STARSTRUCK_X86_64_TERMINAL_APP_H

#include <stdint.h>
#include "renderer2d.h"
#include "terminal_output.h"

/*
 * The Terminal window's body: past output scrolling up, and the prompt
 * with what is being typed on the last line, like a Linux terminal or
 * Windows' command prompt. Drawing only; the shell lives in kernel.c.
 */

#define STARSTRUCK_TERMINAL_APP_INSET 10
#define STARSTRUCK_TERMINAL_APP_LINE_HEIGHT 15
#define STARSTRUCK_TERMINAL_APP_PROMPT_CAPACITY 80U

/* Write the prompt for a working folder, such as "/notes $ ". Returns its
   length; the text is always NUL-terminated when capacity is not 0. */
uint32_t starstruck_terminal_app_prompt(const char *folder, char *out,
                                        uint32_t capacity);

/*
 * Turn what was typed after a command into a full path: "/notes" stays
 * as it is, "notes" is inside `folder`, ".." goes one folder up and "." or
 * nothing means `folder` itself. Writes a NUL-terminated path into out and
 * returns its length, or 0 when it would not fit in capacity.
 */
uint32_t starstruck_terminal_app_resolve(const char *folder,
                                         const char *typed, uint32_t length,
                                         char *out, uint32_t capacity);

/* How many text rows fit in a body of this height (prompt row included). */
uint32_t starstruck_terminal_app_rows(uint32_t height);

/* How many characters fit on a row of a body this wide. */
uint32_t starstruck_terminal_app_columns(uint32_t width);

void starstruck_terminal_app_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_terminal_output *output,
    const char *folder, const char *input);

#endif
