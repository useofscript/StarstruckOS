#include "wraith_store.h"
#include "user_data.h"

/* The pure format functions. The calls WRAITH uses live in kernel.c,
 * next to the user data store they share the disk and buffer with. */

#define SECTION_HEADER_SIZE 4U
#define KEY_SIZE 4U

static const uint8_t wraith_store_magic[4] = { 'S', 'S', 'W', 'S' };

static void put16(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value)
{
    put16(at, value);
    put16(at + 2, value >> 16);
}

static uint32_t get16(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8);
}

static uint32_t get32(const uint8_t *at)
{
    return get16(at) | (get16(at + 2) << 16);
}

static void seal(uint8_t *data, size_t length)
{
    size_t body = length - STARSTRUCK_WRAITH_STORE_HEADER_SIZE;

    data[0] = wraith_store_magic[0];
    data[1] = wraith_store_magic[1];
    data[2] = wraith_store_magic[2];
    data[3] = wraith_store_magic[3];
    put16(data + 4, STARSTRUCK_WRAITH_STORE_VERSION);
    put16(data + 6, 0U);
    put32(data + 8, (uint32_t)body);
    put32(data + 12, starstruck_user_data_crc32(data + STARSTRUCK_WRAITH_STORE_HEADER_SIZE, body));
}

/* The rules each known section's bytes must follow. */
static int section_valid(uint32_t tag, uint32_t key, size_t value_length)
{
    if (tag == STARSTRUCK_WRAITH_SECTION_LIST)
        return key < STARSTRUCK_WRAITH_LISTS && value_length <= STARSTRUCK_WRAITH_LIST_MAX;
    return 1;
}

int starstruck_wraith_store_check(const uint8_t *data, size_t length)
{
    size_t at, other;

    if (data == 0 || length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE ||
        length > STARSTRUCK_WRAITH_STORE_MAX)
        return 0;
    if (data[0] != wraith_store_magic[0] || data[1] != wraith_store_magic[1] ||
        data[2] != wraith_store_magic[2] || data[3] != wraith_store_magic[3] ||
        get16(data + 4) != STARSTRUCK_WRAITH_STORE_VERSION || get16(data + 6) != 0U ||
        get32(data + 8) != length - STARSTRUCK_WRAITH_STORE_HEADER_SIZE ||
        get32(data + 12) != starstruck_user_data_crc32(data + STARSTRUCK_WRAITH_STORE_HEADER_SIZE,
            length - STARSTRUCK_WRAITH_STORE_HEADER_SIZE))
        return 0;
    for (at = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; at < length;
         at += SECTION_HEADER_SIZE + get16(data + at + 2)) {
        size_t section_length;

        if (length - at < SECTION_HEADER_SIZE || data[at] == 0U || data[at + 1] != 0U)
            return 0;
        section_length = get16(data + at + 2);
        if (section_length < KEY_SIZE || length - at - SECTION_HEADER_SIZE < section_length ||
            !section_valid(data[at], get32(data + at + SECTION_HEADER_SIZE),
                section_length - KEY_SIZE))
            return 0;
        /* One section per (tag, key). */
        for (other = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; other < at;
             other += SECTION_HEADER_SIZE + get16(data + other + 2)) {
            if (data[other] == data[at] &&
                get32(data + other + SECTION_HEADER_SIZE) == get32(data + at + SECTION_HEADER_SIZE))
                return 0;
        }
    }
    return 1;
}

size_t starstruck_wraith_store_empty(uint8_t *out, size_t capacity)
{
    if (out == 0 || capacity < STARSTRUCK_WRAITH_STORE_HEADER_SIZE)
        return 0U;
    seal(out, STARSTRUCK_WRAITH_STORE_HEADER_SIZE);
    return STARSTRUCK_WRAITH_STORE_HEADER_SIZE;
}

/* Offset of section (`tag`, `key`) in a valid store, or 0. */
static size_t locate(const uint8_t *data, size_t length, uint32_t tag, uint32_t key)
{
    size_t at;

    for (at = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; at < length;
         at += SECTION_HEADER_SIZE + get16(data + at + 2)) {
        if (data[at] == tag && get32(data + at + SECTION_HEADER_SIZE) == key)
            return at;
    }
    return 0U;
}

int starstruck_wraith_store_find(
    const uint8_t *data, size_t length, uint32_t tag, uint32_t key,
    const uint8_t **value, size_t *value_length)
{
    size_t at;

    if (data == 0 || value == 0 || value_length == 0 ||
        length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE)
        return 0;
    at = locate(data, length, tag, key);
    if (at == 0U)
        return 0;
    *value = data + at + SECTION_HEADER_SIZE + KEY_SIZE;
    *value_length = get16(data + at + 2) - KEY_SIZE;
    return 1;
}

/* Cut `cut` bytes at `at` out of `data` (`length` bytes). */
static void cut_bytes(uint8_t *data, size_t length, size_t at, size_t cut)
{
    size_t i;

    for (i = at; i + cut < length; ++i)
        data[i] = data[i + cut];
}

size_t starstruck_wraith_store_remove(
    uint8_t *data, size_t length, uint32_t tag, uint32_t key)
{
    size_t at;

    if (data == 0 || length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE ||
        length > STARSTRUCK_WRAITH_STORE_MAX)
        return 0U;
    at = locate(data, length, tag, key);
    if (at == 0U)
        return length;
    {
        size_t cut = SECTION_HEADER_SIZE + get16(data + at + 2);
        cut_bytes(data, length, at, cut);
        length -= cut;
    }
    seal(data, length);
    return length;
}

size_t starstruck_wraith_store_put(
    uint8_t *data, size_t length, size_t capacity, uint32_t tag, uint32_t key,
    const uint8_t *value, size_t value_length)
{
    size_t at, old = 0U, i;

    if (data == 0 || (value == 0 && value_length != 0U) || tag == 0U || tag > 0xFFU ||
        length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE || length > capacity ||
        value_length > 0xFFFFU - KEY_SIZE || !section_valid(tag, key, value_length))
        return 0U;
    if (capacity > STARSTRUCK_WRAITH_STORE_MAX)
        capacity = STARSTRUCK_WRAITH_STORE_MAX;
    at = locate(data, length, tag, key);
    if (at != 0U)
        old = SECTION_HEADER_SIZE + get16(data + at + 2);
    /* Check the room first, so a store that is too full is left as it was. */
    if (length - old + SECTION_HEADER_SIZE + KEY_SIZE + value_length > capacity)
        return 0U;
    if (at != 0U) {
        cut_bytes(data, length, at, old);
        length -= old;
    }
    at = length;
    data[at] = (uint8_t)tag;
    data[at + 1] = 0U;
    put16(data + at + 2, (uint32_t)(KEY_SIZE + value_length));
    put32(data + at + SECTION_HEADER_SIZE, key);
    for (i = 0U; i < value_length; ++i)
        data[at + SECTION_HEADER_SIZE + KEY_SIZE + i] = value[i];
    length = at + SECTION_HEADER_SIZE + KEY_SIZE + value_length;
    seal(data, length);
    return length;
}
