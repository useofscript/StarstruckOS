#include "shell.h"

static int is_separator(char value)
{
    return value == ' ' || value == '\t';
}

static int name_matches(
    const char *line,
    size_t name_length,
    const char *name)
{
    size_t i;
    if (name == 0 || name[0] == '\0') return 0;
    for (i = 0U; i < name_length; ++i) {
        if (name[i] == '\0' || name[i] != line[i]) return 0;
    }
    return name[name_length] == '\0';
}

enum starstruck_shell_result starstruck_shell_execute(
    const char *line,
    size_t line_length,
    const struct starstruck_shell_command *commands,
    size_t command_count)
{
    size_t start = 0U, end, args_start, args_end, i;

    if ((line == 0 && line_length != 0U) ||
        (commands == 0 && command_count != 0U))
        return STARSTRUCK_SHELL_INVALID;

    while (start < line_length && is_separator(line[start])) ++start;
    if (start == line_length) return STARSTRUCK_SHELL_EMPTY;

    end = start;
    while (end < line_length && !is_separator(line[end])) ++end;
    args_start = end;
    while (args_start < line_length && is_separator(line[args_start]))
        ++args_start;
    args_end = line_length;
    while (args_end > args_start && is_separator(line[args_end - 1U]))
        --args_end;

    for (i = 0U; i < command_count; ++i) {
        if (commands[i].name == 0 || commands[i].execute == 0)
            return STARSTRUCK_SHELL_INVALID;
        if (name_matches(line + start, end - start, commands[i].name)) {
            const char *arguments = line + args_start;
            size_t argument_length = args_end - args_start;
            return commands[i].execute(
                commands[i].context, arguments, argument_length) == 0
                ? STARSTRUCK_SHELL_OK
                : STARSTRUCK_SHELL_HANDLER_FAILED;
        }
    }

    return STARSTRUCK_SHELL_UNKNOWN_COMMAND;
}
