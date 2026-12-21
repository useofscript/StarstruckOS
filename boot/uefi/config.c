#include "config.h"

#define FIELD_TITLE   (1U << 0)
#define FIELD_KERNEL  (1U << 1)
#define FIELD_INITRD  (1U << 2)
#define FIELD_CMDLINE (1U << 3)

static int is_space(char value)
{
    return value == ' ' || value == '\t';
}

static int is_digit(char value)
{
    return value >= '0' && value <= '9';
}

static int is_name_char(char value)
{
    return (value >= 'a' && value <= 'z') ||
           (value >= '0' && value <= '9') ||
           value == '_' || value == '-';
}

static int key_equals(const char *key, size_t key_size, const char *expected)
{
    size_t index = 0;
    while (expected[index] != '\0') {
        if (index >= key_size || key[index] != expected[index]) {
            return 0;
        }
        ++index;
    }
    return index == key_size;
}

static int copy_value(char *destination, size_t capacity,
                      const char *value, size_t value_size)
{
    size_t index;
    if (capacity == 0U || value_size >= capacity) {
        return 0;
    }
    for (index = 0; index < value_size; ++index) {
        unsigned char character = (unsigned char)value[index];
        if (character < 0x20U || character > 0x7eU) {
            return 0;
        }
        destination[index] = value[index];
    }
    destination[value_size] = '\0';
    return 1;
}

static int valid_name(const char *value, size_t size)
{
    size_t index;
    if (size == 0U || size >= STARSTRUCK_CONFIG_NAME_SIZE) {
        return 0;
    }
    for (index = 0; index < size; ++index) {
        if (!is_name_char(value[index])) {
            return 0;
        }
    }
    return 1;
}

static int valid_path(const char *value, size_t size)
{
    size_t segment_start = 1U;
    size_t index;

    if (size < 2U || size >= STARSTRUCK_CONFIG_PATH_SIZE || value[0] != '\\') {
        return 0;
    }
    for (index = 1U; index <= size; ++index) {
        char character = index == size ? '\\' : value[index];
        if (character == '\\') {
            size_t segment_size = index - segment_start;
            if (segment_size == 0U ||
                (segment_size == 1U && value[segment_start] == '.') ||
                (segment_size == 2U && value[segment_start] == '.' &&
                 value[segment_start + 1U] == '.')) {
                return 0;
            }
            segment_start = index + 1U;
        } else if (!((character >= 'a' && character <= 'z') ||
                     (character >= 'A' && character <= 'Z') ||
                     (character >= '0' && character <= '9') ||
                     character == '_' || character == '-' || character == '.')) {
            return 0;
        }
    }
    return 1;
}

static int parse_decimal(const char *value, size_t size, unsigned int maximum,
                         unsigned int *result)
{
    size_t index;
    unsigned int number = 0U;

    if (size == 0U) {
        return 0;
    }
    for (index = 0; index < size; ++index) {
        unsigned int digit;
        if (!is_digit(value[index])) {
            return 0;
        }
        digit = (unsigned int)(value[index] - '0');
        if (digit > maximum || number > (maximum - digit) / 10U) {
            return 0;
        }
        number = number * 10U + digit;
    }
    if (number > maximum) {
        return 0;
    }
    *result = number;
    return 1;
}

int starstruck_config_parse(
    const char *buffer,
    size_t size,
    struct starstruck_boot_config *config)
{
    size_t offset = 0U;
    unsigned int global_fields = 0U;
    unsigned int entry_fields[STARSTRUCK_CONFIG_MAX_ENTRIES] = {0U};
    char default_name[STARSTRUCK_CONFIG_NAME_SIZE] = {0};
    int active_entry = -1;

    if (buffer == NULL || config == NULL) {
        return STARSTRUCK_CONFIG_ERROR_ARGUMENT;
    }
    if (size == 0U || size > STARSTRUCK_CONFIG_MAX_SIZE) {
        return STARSTRUCK_CONFIG_ERROR_SIZE;
    }

    {
        size_t index;
        unsigned char *bytes = (unsigned char *)config;
        for (index = 0; index < sizeof(*config); ++index) {
            bytes[index] = 0U;
        }
    }
    config->timeout = STARSTRUCK_CONFIG_DEFAULT_TIMEOUT;

    while (offset < size) {
        size_t line_start = offset;
        size_t line_end;
        size_t equals = (size_t)-1;
        size_t key_start;
        size_t key_end;
        size_t value_start;
        size_t value_end;
        size_t index;
        const char *key;
        const char *value;
        size_t key_size;
        size_t value_size;

        while (offset < size && buffer[offset] != '\n' && buffer[offset] != '\r') {
            ++offset;
        }
        line_end = offset;
        while (offset < size && (buffer[offset] == '\n' || buffer[offset] == '\r')) {
            ++offset;
        }

        key_start = line_start;
        key_end = line_end;
        while (key_start < key_end && is_space(buffer[key_start])) {
            ++key_start;
        }
        while (key_end > key_start && is_space(buffer[key_end - 1U])) {
            --key_end;
        }
        if (key_start == key_end || buffer[key_start] == '#') {
            continue;
        }

        for (index = key_start; index < key_end; ++index) {
            if (buffer[index] == '=') {
                equals = index;
                break;
            }
        }
        if (equals == (size_t)-1 || equals == key_start) {
            return STARSTRUCK_CONFIG_ERROR_SYNTAX;
        }

        key = &buffer[key_start];
        key_size = equals - key_start;
        value_start = equals + 1U;
        value_end = key_end;
        while (value_start < value_end && is_space(buffer[value_start])) {
            ++value_start;
        }
        while (value_end > value_start && is_space(buffer[value_end - 1U])) {
            --value_end;
        }
        value = &buffer[value_start];
        value_size = value_end - value_start;

        if (key_equals(key, key_size, "version")) {
            unsigned int parsed;
            if (active_entry >= 0 || (global_fields & 1U) != 0U) {
                return STARSTRUCK_CONFIG_ERROR_DUPLICATE;
            }
            if (!parse_decimal(value, value_size, 1U, &parsed) || parsed != 1U) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
            config->version = parsed;
            global_fields |= 1U;
        } else if (key_equals(key, key_size, "default")) {
            if (active_entry >= 0 || (global_fields & 2U) != 0U) {
                return STARSTRUCK_CONFIG_ERROR_DUPLICATE;
            }
            if (!valid_name(value, value_size) ||
                !copy_value(default_name, sizeof(default_name), value, value_size)) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
            global_fields |= 2U;
        } else if (key_equals(key, key_size, "timeout")) {
            unsigned int parsed;
            if (active_entry >= 0 || (global_fields & 4U) != 0U) {
                return STARSTRUCK_CONFIG_ERROR_DUPLICATE;
            }
            if (!parse_decimal(value, value_size, STARSTRUCK_CONFIG_MAX_TIMEOUT, &parsed)) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
            config->timeout = parsed;
            global_fields |= 4U;
        } else if (key_equals(key, key_size, "entry")) {
            struct starstruck_boot_entry *entry;
            if (!valid_name(value, value_size)) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
            if (config->entry_count >= STARSTRUCK_CONFIG_MAX_ENTRIES) {
                return STARSTRUCK_CONFIG_ERROR_LIMIT;
            }
            for (index = 0; index < config->entry_count; ++index) {
                size_t name_index = 0U;
                while (config->entries[index].name[name_index] != '\0' &&
                       name_index < STARSTRUCK_CONFIG_NAME_SIZE) {
                    if (name_index >= value_size ||
                        config->entries[index].name[name_index] != value[name_index]) {
                        break;
                    }
                    ++name_index;
                }
                if (name_index == value_size &&
                    config->entries[index].name[name_index] == '\0') {
                    return STARSTRUCK_CONFIG_ERROR_DUPLICATE;
                }
            }
            active_entry = (int)config->entry_count;
            entry = &config->entries[config->entry_count++];
            if (!copy_value(entry->name, sizeof(entry->name), value, value_size)) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
        } else {
            struct starstruck_boot_entry *entry;
            unsigned int field;
            char *destination;
            size_t capacity;

            if (active_entry < 0) {
                return STARSTRUCK_CONFIG_ERROR_SYNTAX;
            }
            entry = &config->entries[(unsigned int)active_entry];
            if (key_equals(key, key_size, "title")) {
                field = FIELD_TITLE;
                destination = entry->title;
                capacity = sizeof(entry->title);
            } else if (key_equals(key, key_size, "kernel")) {
                field = FIELD_KERNEL;
                destination = entry->kernel_path;
                capacity = sizeof(entry->kernel_path);
            } else if (key_equals(key, key_size, "initrd")) {
                field = FIELD_INITRD;
                destination = entry->initrd_path;
                capacity = sizeof(entry->initrd_path);
            } else if (key_equals(key, key_size, "cmdline")) {
                field = FIELD_CMDLINE;
                destination = entry->command_line;
                capacity = sizeof(entry->command_line);
            } else {
                return STARSTRUCK_CONFIG_ERROR_SYNTAX;
            }
            if ((entry_fields[(unsigned int)active_entry] & field) != 0U) {
                return STARSTRUCK_CONFIG_ERROR_DUPLICATE;
            }
            if (field == FIELD_KERNEL || field == FIELD_INITRD) {
                if (!valid_path(value, value_size)) {
                    return STARSTRUCK_CONFIG_ERROR_VALUE;
                }
            } else if (field == FIELD_TITLE) {
                if (value_size == 0U) {
                    return STARSTRUCK_CONFIG_ERROR_VALUE;
                }
            }
            if (!copy_value(destination, capacity, value, value_size)) {
                return STARSTRUCK_CONFIG_ERROR_VALUE;
            }
            entry_fields[(unsigned int)active_entry] |= field;
        }
    }

    if ((global_fields & 3U) != 3U || config->entry_count == 0U) {
        return STARSTRUCK_CONFIG_ERROR_MISSING;
    }

    {
        unsigned int index;
        int default_found = 0;
        for (index = 0; index < config->entry_count; ++index) {
            size_t entry_name_size = 0U;
            if ((entry_fields[index] & FIELD_KERNEL) == 0U) {
                return STARSTRUCK_CONFIG_ERROR_MISSING;
            }
            while (entry_name_size < STARSTRUCK_CONFIG_NAME_SIZE &&
                   config->entries[index].name[entry_name_size] != '\0') {
                ++entry_name_size;
            }
            if (key_equals(config->entries[index].name, entry_name_size, default_name)) {
                config->default_entry = index;
                default_found = 1;
            }
            if ((entry_fields[index] & FIELD_TITLE) == 0U) {
                size_t name_size = 0U;
                while (config->entries[index].name[name_size] != '\0') {
                    ++name_size;
                }
                (void)copy_value(config->entries[index].title,
                                 sizeof(config->entries[index].title),
                                 config->entries[index].name,
                                 name_size);
            }
        }
        if (!default_found) {
            return STARSTRUCK_CONFIG_ERROR_MISSING;
        }
    }

    return STARSTRUCK_CONFIG_OK;
}

int starstruck_config_command_line_has_word(
    const char *command_line,
    const char *word)
{
    size_t word_size = 0U;
    size_t index = 0U;

    if (command_line == NULL || word == NULL) {
        return 0;
    }
    while (word[word_size] != '\0') {
        if (word[word_size] == ' ' || word_size >= STARSTRUCK_CONFIG_CMDLINE_SIZE) {
            return 0;
        }
        ++word_size;
    }
    if (word_size == 0U) {
        return 0;
    }
    while (index < STARSTRUCK_CONFIG_CMDLINE_SIZE && command_line[index] != '\0') {
        size_t start;
        while (index < STARSTRUCK_CONFIG_CMDLINE_SIZE && command_line[index] == ' ') {
            ++index;
        }
        start = index;
        while (index < STARSTRUCK_CONFIG_CMDLINE_SIZE &&
               command_line[index] != '\0' && command_line[index] != ' ') {
            ++index;
        }
        if (index - start == word_size) {
            size_t i = 0U;
            while (i < word_size && command_line[start + i] == word[i]) {
                ++i;
            }
            if (i == word_size) {
                return 1;
            }
        }
    }
    return 0;
}
