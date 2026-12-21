#include <stdio.h>
#include <string.h>
#include "config.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static const char valid_config[] =
    "# StarstruckOS test configuration\n"
    "version=1\n"
    "default=normal\n"
    "timeout=0\n"
    "entry=normal\n"
    "title=StarstruckOS\n"
    "kernel=\\EFI\\STARSTRUCK\\kernel.elf\n"
    "initrd=\\EFI\\STARSTRUCK\\initrd.img\n"
    "cmdline=quiet loglevel=3\n"
    "entry=recovery\n"
    "kernel=\\EFI\\STARSTRUCK\\recovery.elf\n";

int main(void)
{
    struct starstruck_boot_config config;
    char malformed[sizeof(valid_config)];

    CHECK(starstruck_config_parse(valid_config, sizeof(valid_config) - 1U, &config) ==
          STARSTRUCK_CONFIG_OK);
    CHECK(config.version == 1U);
    CHECK(config.timeout == 0U);
    CHECK(config.entry_count == 2U);
    CHECK(config.default_entry == 0U);
    CHECK(strcmp(config.entries[0].name, "normal") == 0);
    CHECK(strcmp(config.entries[0].title, "StarstruckOS") == 0);
    CHECK(strcmp(config.entries[0].kernel_path, "\\EFI\\STARSTRUCK\\kernel.elf") == 0);
    CHECK(strcmp(config.entries[0].initrd_path, "\\EFI\\STARSTRUCK\\initrd.img") == 0);
    CHECK(strcmp(config.entries[0].command_line, "quiet loglevel=3") == 0);
    CHECK(strcmp(config.entries[1].title, "recovery") == 0);

    CHECK(starstruck_config_parse(NULL, 1U, &config) == STARSTRUCK_CONFIG_ERROR_ARGUMENT);
    CHECK(starstruck_config_parse(valid_config, 0U, &config) == STARSTRUCK_CONFIG_ERROR_SIZE);
    CHECK(starstruck_config_parse(valid_config, STARSTRUCK_CONFIG_MAX_SIZE + 1U, &config) ==
          STARSTRUCK_CONFIG_ERROR_SIZE);

    strcpy(malformed, "version=1\ndefault=normal\ntimeout=31\nentry=normal\nkernel=\\EFI\\kernel.elf\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_VALUE);

    strcpy(malformed, "version=1\ndefault=normal\nentry=normal\nkernel=\\EFI\\..\\evil.elf\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_VALUE);

    strcpy(malformed, "version=1\ndefault=missing\nentry=normal\nkernel=\\EFI\\kernel.elf\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_MISSING);

    strcpy(malformed, "version=1\ndefault=normal\nentry=normal\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_MISSING);

    strcpy(malformed, "version=1\nversion=1\ndefault=normal\nentry=normal\nkernel=\\EFI\\kernel.elf\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_DUPLICATE);

    strcpy(malformed, "version=1\ndefault=normal\nunknown=value\n");
    CHECK(starstruck_config_parse(malformed, strlen(malformed), &config) ==
          STARSTRUCK_CONFIG_ERROR_SYNTAX);

    CHECK(starstruck_config_command_line_has_word("quiet live", "live") == 1);
    CHECK(starstruck_config_command_line_has_word("live", "live") == 1);
    CHECK(starstruck_config_command_line_has_word("  live  quiet", "live") == 1);
    CHECK(starstruck_config_command_line_has_word("quiet", "live") == 0);
    CHECK(starstruck_config_command_line_has_word("quiet alive", "live") == 0);
    CHECK(starstruck_config_command_line_has_word("quiet lively", "live") == 0);
    CHECK(starstruck_config_command_line_has_word("live=0", "live") == 0);
    CHECK(starstruck_config_command_line_has_word("", "live") == 0);
    CHECK(starstruck_config_command_line_has_word(NULL, "live") == 0);
    CHECK(starstruck_config_command_line_has_word("live", "") == 0);
    CHECK(starstruck_config_command_line_has_word("live", NULL) == 0);
    {
        char unterminated[STARSTRUCK_CONFIG_CMDLINE_SIZE + 8U];
        memset(unterminated, 'a', sizeof(unterminated));
        CHECK(starstruck_config_command_line_has_word(unterminated, "live") == 0);
    }
    CHECK(starstruck_config_parse(
              "version=1\ndefault=live\nentry=live\nkernel=\\EFI\\k.elf\ncmdline=quiet live\n",
              strlen("version=1\ndefault=live\nentry=live\nkernel=\\EFI\\k.elf\ncmdline=quiet live\n"),
              &config) == STARSTRUCK_CONFIG_OK);
    CHECK(starstruck_config_command_line_has_word(config.entries[0].command_line, "live") == 1);

    puts("UEFI configuration parser tests passed.");
    return 0;
}
