#include "wraith_store.h"
#include "user_data.h"

/* The pure format functions. The calls WRAITH uses live in kernel.c,
 * next to the user data store they share the disk and buffer with. */

#define SECTION_HEADER_SIZE 4U
#define KEY_SIZE 4U
#define ITEM_HEADER_SIZE 10U
#define ITEM_PATH_MAX (STARSTRUCK_VFS_PATH_CAPACITY - 1U)
#define ITEM_FLAGS_KNOWN STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE

/* rust/wraith/src/quarantine.rs's MASK, so the stored bytes match WRAITH's
 * own quarantine format. */
static const uint8_t wraith_mask_key[16] = {
    0x5a, 0xc3, 0x96, 0x3c, 0xa5, 0x69, 0xf0, 0x0f,
    0x87, 0x78, 0xe1, 0x1e, 0xd2, 0x2d, 0xb4, 0x4b
};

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

void starstruck_wraith_mask(uint8_t *bytes, size_t length, uint64_t offset)
{
    size_t i;

    if (bytes == 0)
        return;
    for (i = 0U; i < length; ++i)
        bytes[i] ^= wraith_mask_key[(offset + i) % sizeof(wraith_mask_key)];
}

/* An item's value (after its key) is laid out right. */
static int item_valid(const uint8_t *value, size_t value_length)
{
    size_t path_length, record_length, size;

    if (value_length < ITEM_HEADER_SIZE)
        return 0;
    path_length = value[1];
    record_length = get16(value + 2);
    size = get16(value + 4);
    return (value[0] & ~ITEM_FLAGS_KNOWN) == 0U && path_length != 0U &&
        path_length <= ITEM_PATH_MAX && record_length <= STARSTRUCK_WRAITH_RECORD_MAX &&
        size <= STARSTRUCK_VFS_CONTENT_CAPACITY &&
        value_length == ITEM_HEADER_SIZE + path_length + record_length + size &&
        value[ITEM_HEADER_SIZE] == '/';
}

/* The rules each known section's bytes must follow. */
static int section_valid(uint32_t tag, uint32_t key, const uint8_t *value, size_t value_length)
{
    if (tag == STARSTRUCK_WRAITH_SECTION_LIST)
        return key < STARSTRUCK_WRAITH_LISTS && value_length <= STARSTRUCK_WRAITH_LIST_MAX;
    if (tag == STARSTRUCK_WRAITH_SECTION_QUARANTINE)
        return key != 0U && (value == 0 || item_valid(value, value_length));
    if (tag == STARSTRUCK_WRAITH_SECTION_COUNTER)
        return key == 0U && value_length == 4U && (value == 0 || get32(value) != 0U);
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
                data + at + SECTION_HEADER_SIZE + KEY_SIZE, section_length - KEY_SIZE))
            return 0;
        /* One section per (tag, key). */
        for (other = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; other < at;
             other += SECTION_HEADER_SIZE + get16(data + other + 2)) {
            if (data[other] == data[at] &&
                get32(data + other + SECTION_HEADER_SIZE) == get32(data + at + SECTION_HEADER_SIZE))
                return 0;
        }
    }
    /* Every item number is below the counter, so none is given twice. */
    {
        uint32_t next = 0U;
        const uint8_t *value;
        size_t value_length;

        if (starstruck_wraith_store_find(data, length, STARSTRUCK_WRAITH_SECTION_COUNTER, 0U,
                &value, &value_length))
            next = get32(value);
        for (at = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; at < length;
             at += SECTION_HEADER_SIZE + get16(data + at + 2)) {
            if (data[at] == STARSTRUCK_WRAITH_SECTION_QUARANTINE &&
                get32(data + at + SECTION_HEADER_SIZE) >= next)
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
        value_length > 0xFFFFU - KEY_SIZE || !section_valid(tag, key, value, value_length))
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

uint32_t starstruck_wraith_quarantine_next_item(const uint8_t *data, size_t length)
{
    const uint8_t *value;
    size_t value_length;

    if (data != 0 && starstruck_wraith_store_find(data, length,
            STARSTRUCK_WRAITH_SECTION_COUNTER, 0U, &value, &value_length) &&
        value_length == 4U)
        return get32(value);
    return 1U;
}

size_t starstruck_wraith_quarantine_append(
    uint8_t *data, size_t length, size_t capacity, uint8_t flags, uint32_t file_id,
    const char *path, const uint8_t *record, size_t record_length,
    const uint8_t *content, size_t size)
{
    uint8_t counter[4];
    size_t path_length = 0U, value_length, need, at, i;
    uint32_t item;
    const uint8_t *value;
    size_t old_counter;

    if (data == 0 || path == 0 || (record == 0 && record_length != 0U) ||
        (content == 0 && size != 0U) || (flags & ~ITEM_FLAGS_KNOWN) != 0U ||
        record_length > STARSTRUCK_WRAITH_RECORD_MAX || size > STARSTRUCK_VFS_CONTENT_CAPACITY ||
        length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE || length > capacity)
        return 0U;
    while (path_length <= ITEM_PATH_MAX && path[path_length] != '\0')
        ++path_length;
    if (path_length == 0U || path_length > ITEM_PATH_MAX || path[0] != '/')
        return 0U;
    if (capacity > STARSTRUCK_WRAITH_STORE_MAX)
        capacity = STARSTRUCK_WRAITH_STORE_MAX;
    item = starstruck_wraith_quarantine_next_item(data, length);
    if (item == 0xFFFFFFFFU)
        return 0U;
    value_length = ITEM_HEADER_SIZE + path_length + record_length + size;
    old_counter = starstruck_wraith_store_find(data, length, STARSTRUCK_WRAITH_SECTION_COUNTER, 0U,
        &value, &i) ? 0U : SECTION_HEADER_SIZE + KEY_SIZE + 4U;
    need = SECTION_HEADER_SIZE + KEY_SIZE + value_length + old_counter;
    if (length + need > capacity)
        return 0U;
    /* The item, written straight onto the end; then the counter. */
    at = length;
    data[at] = STARSTRUCK_WRAITH_SECTION_QUARANTINE;
    data[at + 1] = 0U;
    put16(data + at + 2, (uint32_t)(KEY_SIZE + value_length));
    put32(data + at + 4, item);
    at += SECTION_HEADER_SIZE + KEY_SIZE;
    data[at] = flags;
    data[at + 1] = (uint8_t)path_length;
    put16(data + at + 2, (uint32_t)record_length);
    put16(data + at + 4, (uint32_t)size);
    put32(data + at + 6, file_id);
    at += ITEM_HEADER_SIZE;
    for (i = 0U; i < path_length; ++i)
        data[at++] = (uint8_t)path[i];
    for (i = 0U; i < record_length; ++i)
        data[at++] = record[i];
    for (i = 0U; i < size; ++i)
        data[at + i] = content[i];
    starstruck_wraith_mask(data + at, size, 0U);
    at += size;
    put32(counter, item + 1U);
    /* Room for the counter was counted above, so this cannot fail. */
    return starstruck_wraith_store_put(data, at, capacity, STARSTRUCK_WRAITH_SECTION_COUNTER, 0U,
        counter, sizeof(counter));
}

static void view_of(const uint8_t *section, struct starstruck_wraith_quarantine_view *view)
{
    const uint8_t *value = section + SECTION_HEADER_SIZE + KEY_SIZE;

    view->item = get32(section + SECTION_HEADER_SIZE);
    view->flags = value[0];
    view->path_length = value[1];
    view->record_length = get16(value + 2);
    view->size = get16(value + 4);
    view->file_id = get32(value + 6);
    view->path = value + ITEM_HEADER_SIZE;
    view->record = view->path + view->path_length;
    view->masked = view->record + view->record_length;
}

int starstruck_wraith_quarantine_find(
    const uint8_t *data, size_t length, uint32_t item,
    struct starstruck_wraith_quarantine_view *view)
{
    size_t at;

    if (data == 0 || view == 0 || length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE)
        return 0;
    at = locate(data, length, STARSTRUCK_WRAITH_SECTION_QUARANTINE, item);
    if (at == 0U)
        return 0;
    view_of(data + at, view);
    return 1;
}

int starstruck_wraith_quarantine_at(
    const uint8_t *data, size_t length, size_t index,
    struct starstruck_wraith_quarantine_view *view)
{
    size_t at;

    if (data == 0 || view == 0 || length < STARSTRUCK_WRAITH_STORE_HEADER_SIZE)
        return 0;
    for (at = STARSTRUCK_WRAITH_STORE_HEADER_SIZE; at < length;
         at += SECTION_HEADER_SIZE + get16(data + at + 2)) {
        if (data[at] != STARSTRUCK_WRAITH_SECTION_QUARANTINE)
            continue;
        if (index-- == 0U) {
            view_of(data + at, view);
            return 1;
        }
    }
    return 0;
}
