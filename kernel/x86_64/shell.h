#ifndef STARSTRUCK_X86_64_SHELL_H
#define STARSTRUCK_X86_64_SHELL_H

#include <stddef.h>

typedef int (*starstruck_shell_command_fn)(
    void *context, const char *arguments, size_t argument_length);

struct starstruck_shell_command {
    const char *name;
    starstruck_shell_command_fn execute;
    void *context;
};

enum starstruck_shell_result {
    STARSTRUCK_SHELL_OK = 0,
    STARSTRUCK_SHELL_EMPTY = 1,
    STARSTRUCK_SHELL_UNKNOWN_COMMAND = 2,
    STARSTRUCK_SHELL_INVALID = 3,
    STARSTRUCK_SHELL_HANDLER_FAILED = 4
};

/*
 * Dispatch one bounded input line against a caller-owned command table.
 * Only spaces and tabs delimit the command token. The handler receives the
 * remaining argument slice without leading/trailing spaces or tabs.
 * No allocation, global state, or command execution policy is imposed here.
 */
enum starstruck_shell_result starstruck_shell_execute(
    const char *line,
    size_t line_length,
    const struct starstruck_shell_command *commands,
    size_t command_count);

#endif
