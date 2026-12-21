#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "terminal_output.h"

int main(void)
{
    struct starstruck_terminal_output output;
    size_t i;
    char long_line[STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY + 12U];
    char oversized[STARSTRUCK_TERMINAL_OUTPUT_MAX_WRITE + 1U];

    starstruck_terminal_output_init(&output);
    assert(output.count == 0U);
    assert(starstruck_terminal_output_write(&output, "one\ntwo\nthree", 13U));
    assert(output.count == 3U);
    assert(strcmp(starstruck_terminal_output_line(&output, 0U), "one") == 0);
    assert(strcmp(starstruck_terminal_output_line(&output, 2U), "three") == 0);
    assert(starstruck_terminal_output_line(&output, 3U) == 0);

    starstruck_terminal_output_clear(&output);
    assert(starstruck_terminal_output_write(&output, "first", 5U));
    assert(starstruck_terminal_output_write(&output, " second\nthird", 13U));
    assert(output.count == 2U);
    assert(strcmp(starstruck_terminal_output_line(&output, 0U),
        "first second") == 0);
    assert(strcmp(starstruck_terminal_output_line(&output, 1U),
        "third") == 0);
    assert(starstruck_terminal_output_write(&output, "\n", 1U));
    assert(output.count == 2U);
    assert(strcmp(starstruck_terminal_output_line(&output, 1U), "third") == 0);

    starstruck_terminal_output_clear(&output);
    assert(starstruck_terminal_output_write(
        &output, "first\r\nsecond\r\n", 15U));
    assert(output.count == 2U);
    assert(strcmp(starstruck_terminal_output_line(&output, 0U), "first") == 0);
    assert(strcmp(starstruck_terminal_output_line(&output, 1U), "second") == 0);

    starstruck_terminal_output_clear(&output);
    assert(starstruck_terminal_output_write(&output, "\n\n", 2U));
    assert(output.count == 2U);
    assert(strcmp(starstruck_terminal_output_line(&output, 0U), "") == 0);
    assert(strcmp(starstruck_terminal_output_line(&output, 1U), "") == 0);

    starstruck_terminal_output_clear(&output);
    {
        const char control_bytes[] = {'A', '\0', 'B', '\x1B', 'C', '\x7F'};
        assert(starstruck_terminal_output_write(
            &output, control_bytes, sizeof(control_bytes)));
        assert(output.count == 1U);
        assert(strcmp(starstruck_terminal_output_line(&output, 0U),
            "A?B?C?") == 0);
    }

    starstruck_terminal_output_clear(&output);
    assert(starstruck_terminal_output_write(&output, "abc\bD\tZ\n", 8U));
    assert(strcmp(starstruck_terminal_output_line(&output, 0U),
        "abD Z") == 0);

    starstruck_terminal_output_clear(&output);
    for (i = 0U; i < sizeof(long_line); ++i)
        long_line[i] = 'x';
    assert(starstruck_terminal_output_write(
        &output, long_line, sizeof(long_line)));
    assert(output.count == 2U);
    assert(strlen(starstruck_terminal_output_line(&output, 0U)) ==
        STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY - 1U);
    assert(strlen(starstruck_terminal_output_line(&output, 1U)) == 13U);

    starstruck_terminal_output_clear(&output);
    assert(output.count == 0U);
    /* Two lines more than the ring holds: the oldest two drop off. */
    for (i = 0U; i < STARSTRUCK_TERMINAL_OUTPUT_LINES + 2U; ++i) {
        char letter = (char)('A' + i);
        assert(starstruck_terminal_output_write(&output, &letter, 1U));
        assert(starstruck_terminal_output_write(&output, "\n", 1U));
    }
    assert(output.count == STARSTRUCK_TERMINAL_OUTPUT_LINES);
    assert(starstruck_terminal_output_line(&output, 0U)[0] == 'C');
    assert(starstruck_terminal_output_line(&output,
        STARSTRUCK_TERMINAL_OUTPUT_LINES - 1U)[0] ==
        (char)('A' + STARSTRUCK_TERMINAL_OUTPUT_LINES + 1U));
    assert(!starstruck_terminal_output_write(0, "x", 1U));
    assert(!starstruck_terminal_output_write(&output, 0, 1U));
    assert(!starstruck_terminal_output_write(
        &output, oversized, sizeof(oversized)));
    assert(starstruck_terminal_output_write(&output, 0, 0U));
    assert(output.count == STARSTRUCK_TERMINAL_OUTPUT_LINES);
    return 0;
}
