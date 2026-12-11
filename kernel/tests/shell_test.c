#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "shell.h"

struct capture {
    size_t calls;
    char arguments[32];
    size_t length;
    int fail;
};

static int capture_command(void *context, const char *arguments, size_t length)
{
    struct capture *capture = (struct capture *)context;
    size_t i;
    if (capture == 0 || length >= sizeof(capture->arguments)) return 1;
    ++capture->calls;
    capture->length = length;
    for (i = 0U; i < length; ++i) capture->arguments[i] = arguments[i];
    capture->arguments[length] = '\0';
    return capture->fail;
}

int main(void)
{
    struct capture state = {0U, {0}, 0U, 0};
    const struct starstruck_shell_command commands[] = {
        {"echo", capture_command, &state},
        {"help", capture_command, &state}
    };

    assert(starstruck_shell_execute("   ", 3U, commands, 2U) ==
           STARSTRUCK_SHELL_EMPTY);
    assert(starstruck_shell_execute(" echo  hello world  ", 20U,
           commands, 2U) == STARSTRUCK_SHELL_OK);
    assert(state.calls == 1U);
    assert(state.length == 11U);
    assert(strcmp(state.arguments, "hello world") == 0);

    assert(starstruck_shell_execute("echo", 4U, commands, 2U) ==
           STARSTRUCK_SHELL_OK);
    assert(state.length == 0U);
    assert(strcmp(state.arguments, "") == 0);

    assert(starstruck_shell_execute("echoes hi", 9U, commands, 2U) ==
           STARSTRUCK_SHELL_UNKNOWN_COMMAND);
    assert(starstruck_shell_execute("unknown", 7U, commands, 2U) ==
           STARSTRUCK_SHELL_UNKNOWN_COMMAND);

    state.fail = 1;
    assert(starstruck_shell_execute("help x", 6U, commands, 2U) ==
           STARSTRUCK_SHELL_HANDLER_FAILED);
    assert(starstruck_shell_execute(0, 1U, commands, 2U) ==
           STARSTRUCK_SHELL_INVALID);
    assert(starstruck_shell_execute("x", 1U, 0, 1U) ==
           STARSTRUCK_SHELL_INVALID);
    assert(starstruck_shell_execute("x", 1U, commands, 0U) ==
           STARSTRUCK_SHELL_UNKNOWN_COMMAND);

    return 0;
}
