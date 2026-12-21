#ifndef STARSTRUCK_TESTS_SETUP_DEFAULTS_CONF_H
#define STARSTRUCK_TESTS_SETUP_DEFAULTS_CONF_H

/*
 * Host-test helper: read one number from etc/starstruckos/setup-defaults.conf
 * so that code keeping its own copy of a first-boot default is checked
 * against the one file that scripts/check-setup-defaults.py polices
 * (its C_MIRRORS list names every such copy). Tests run from the repository
 * root, as `make test` does.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STARSTRUCK_SETUP_DEFAULTS_PATH "etc/starstruckos/setup-defaults.conf"

/* The value of KEY as a whole number; the test fails if KEY is missing. */
static long starstruck_setup_default(const char *key)
{
    char line[300];
    size_t key_length = strlen(key);
    FILE *file = fopen(STARSTRUCK_SETUP_DEFAULTS_PATH, "r");
    if (file == NULL) {
        fprintf(stderr, "cannot open %s (run from the repository root)\n",
                STARSTRUCK_SETUP_DEFAULTS_PATH);
        abort();
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        if (strncmp(line, key, key_length) == 0 && line[key_length] == '=') {
            char *end = NULL;
            long value = strtol(line + key_length + 1, &end, 10);
            assert(end != line + key_length + 1);
            fclose(file);
            return value;
        }
    }
    fclose(file);
    fprintf(stderr, "%s is missing from %s\n", key, STARSTRUCK_SETUP_DEFAULTS_PATH);
    abort();
}

#endif
