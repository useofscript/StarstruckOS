#ifndef STARSTRUCK_UEFI_CONFIG_H
#define STARSTRUCK_UEFI_CONFIG_H

#include <stddef.h>

#define STARSTRUCK_CONFIG_MAX_SIZE 4096U
#define STARSTRUCK_CONFIG_MAX_ENTRIES 4U
#define STARSTRUCK_CONFIG_NAME_SIZE 32U
#define STARSTRUCK_CONFIG_TITLE_SIZE 64U
#define STARSTRUCK_CONFIG_PATH_SIZE 128U
#define STARSTRUCK_CONFIG_CMDLINE_SIZE 256U
#define STARSTRUCK_CONFIG_DEFAULT_TIMEOUT 3U
#define STARSTRUCK_CONFIG_MAX_TIMEOUT 30U

enum starstruck_config_error {
    STARSTRUCK_CONFIG_OK = 0,
    STARSTRUCK_CONFIG_ERROR_ARGUMENT = 1,
    STARSTRUCK_CONFIG_ERROR_SIZE = 2,
    STARSTRUCK_CONFIG_ERROR_SYNTAX = 3,
    STARSTRUCK_CONFIG_ERROR_DUPLICATE = 4,
    STARSTRUCK_CONFIG_ERROR_VALUE = 5,
    STARSTRUCK_CONFIG_ERROR_LIMIT = 6,
    STARSTRUCK_CONFIG_ERROR_MISSING = 7
};

struct starstruck_boot_entry {
    char name[STARSTRUCK_CONFIG_NAME_SIZE];
    char title[STARSTRUCK_CONFIG_TITLE_SIZE];
    char kernel_path[STARSTRUCK_CONFIG_PATH_SIZE];
    char initrd_path[STARSTRUCK_CONFIG_PATH_SIZE];
    char command_line[STARSTRUCK_CONFIG_CMDLINE_SIZE];
};

struct starstruck_boot_config {
    unsigned int version;
    unsigned int timeout;
    unsigned int default_entry;
    unsigned int entry_count;
    struct starstruck_boot_entry entries[STARSTRUCK_CONFIG_MAX_ENTRIES];
};

/* Parses a bounded version-1 configuration. Returns STARSTRUCK_CONFIG_* above. */
int starstruck_config_parse(
    const char *buffer,
    size_t size,
    struct starstruck_boot_config *config);

/*
 * Returns 1 when word appears in command_line as a whole word (words are
 * separated by spaces), 0 otherwise or for NULL/empty input. Reads at most
 * STARSTRUCK_CONFIG_CMDLINE_SIZE bytes.
 */
int starstruck_config_command_line_has_word(
    const char *command_line,
    const char *word);

#endif
