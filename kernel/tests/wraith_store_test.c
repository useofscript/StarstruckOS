#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "user_data.h"
#include "wraith_store.h"

static uint8_t store[STARSTRUCK_WRAITH_STORE_MAX];
static uint8_t copy[STARSTRUCK_WRAITH_STORE_MAX];

static void expect_list(const uint8_t *data, size_t length, uint32_t list,
                        const uint8_t *want, size_t want_length)
{
    const uint8_t *value = 0;
    size_t value_length = 99U;

    assert(starstruck_wraith_store_find(data, length, STARSTRUCK_WRAITH_SECTION_LIST, list,
        &value, &value_length));
    assert(value_length == want_length);
    assert(want_length == 0U || memcmp(value, want, want_length) == 0);
}

static void empty_store(void)
{
    const uint8_t *value;
    size_t value_length, length;

    length = starstruck_wraith_store_empty(store, sizeof(store));
    assert(length == STARSTRUCK_WRAITH_STORE_HEADER_SIZE);
    assert(memcmp(store, "SSWS", 4U) == 0);
    assert(starstruck_wraith_store_check(store, length));
    assert(!starstruck_wraith_store_find(store, length, STARSTRUCK_WRAITH_SECTION_LIST, 0U,
        &value, &value_length));
    assert(starstruck_wraith_store_empty(store, 15U) == 0U);
    assert(starstruck_wraith_store_empty(0, 64U) == 0U);
}

static void lists_put_replace_remove(void)
{
    static const uint8_t allowed[] = "0123456789abcdef0123456789abcdef";
    static const uint8_t state[] = { 7, 0, 0, 0, 0, 0, 0, 0 };
    static const uint8_t state2[] = { 9, 0, 0, 0, 0, 0, 0, 1 };
    uint8_t big[STARSTRUCK_WRAITH_LIST_MAX + 1U];
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    size_t before;

    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_ALLOWED, allowed, 32U);
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_STATE, state, sizeof(state));
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_ALLOWED, allowed, 32U);
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_STATE, state, sizeof(state));

    /* Replacing keeps one section and the others unchanged. */
    before = length;
    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_STATE, state2, sizeof(state2));
    assert(length == before && starstruck_wraith_store_check(store, length));
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_STATE, state2, sizeof(state2));
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_ALLOWED, allowed, 32U);
    /* An empty list is a list. */
    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_ALLOWED, 0, 0U);
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_ALLOWED, 0, 0U);

    /* A full-size list fits; one byte more, or a list number past 3, does not. */
    memset(big, 0xA5, sizeof(big));
    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_SPARE, big,
        STARSTRUCK_WRAITH_LIST_MAX);
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    memcpy(copy, store, length);
    assert(starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_SPARE, big, sizeof(big)) == 0U);
    assert(starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LISTS, state, sizeof(state)) == 0U);
    /* Too little room: refused, store unchanged. */
    assert(starstruck_wraith_store_put(store, length, length + 8U,
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_SETTINGS, state, sizeof(state)) == 0U);
    assert(memcmp(copy, store, length) == 0);
    /* Bad arguments. */
    assert(starstruck_wraith_store_put(store, length, sizeof(store), 0U, 0U, state, 1U) == 0U);
    assert(starstruck_wraith_store_put(store, length, sizeof(store), 256U, 0U, state, 1U) == 0U);
    assert(starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, 0U, 0, 1U) == 0U);
    assert(starstruck_wraith_store_put(0, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, 0U, state, 1U) == 0U);

    /* Remove. */
    length = starstruck_wraith_store_remove(store, length, STARSTRUCK_WRAITH_SECTION_LIST,
        STARSTRUCK_WRAITH_LIST_SPARE);
    assert(starstruck_wraith_store_check(store, length));
    {
        const uint8_t *value;
        size_t value_length;
        assert(!starstruck_wraith_store_find(store, length, STARSTRUCK_WRAITH_SECTION_LIST,
            STARSTRUCK_WRAITH_LIST_SPARE, &value, &value_length));
    }
    expect_list(store, length, STARSTRUCK_WRAITH_LIST_STATE, state2, sizeof(state2));
    assert(starstruck_wraith_store_remove(store, length, STARSTRUCK_WRAITH_SECTION_LIST,
        STARSTRUCK_WRAITH_LIST_SPARE) == length);
}

static void unknown_sections_are_kept(void)
{
    static const uint8_t state[] = { 1, 2, 3 };
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    const uint8_t *value;
    size_t value_length;

    /* A section of a tag this code does not know (as a later version may add). */
    length = starstruck_wraith_store_put(store, length, sizeof(store), 9U, 1234U,
        (const uint8_t *)"later", 5U);
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, 1U, state, 3U);
    assert(starstruck_wraith_store_find(store, length, 9U, 1234U, &value, &value_length));
    assert(value_length == 5U && memcmp(value, "later", 5U) == 0);
}

static void damage_is_refused(void)
{
    static const uint8_t allowed[] = "an allow-list entry, 32 bytes!!";
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    size_t i;

    length = starstruck_wraith_store_put(store, length, sizeof(store),
        STARSTRUCK_WRAITH_SECTION_LIST, STARSTRUCK_WRAITH_LIST_ALLOWED, allowed, 32U);
    /* Every flipped byte and every cut is caught. */
    for (i = 0U; i < length; ++i) {
        memcpy(copy, store, length);
        copy[i] ^= 0x41U;
        assert(!starstruck_wraith_store_check(copy, length));
        assert(!starstruck_wraith_store_check(store, i));
    }
    assert(!starstruck_wraith_store_check(0, length));

    /* Sealed but wrong inside: a duplicate section, a bad list number, a
     * short section, a zero tag, a list that is too long. */
    {
        size_t n;
        uint32_t crc;

        struct { uint8_t bytes[24]; size_t length; } cases[] = {
            { { 1,0,4,0, 0,0,0,0,  1,0,4,0, 0,0,0,0 }, 16U },
            { { 1,0,4,0, 4,0,0,0 }, 8U },
            { { 1,0,3,0, 0,0,0 }, 7U },
            { { 0,0,4,0, 0,0,0,0 }, 8U },
            { { 1,1,4,0, 0,0,0,0 }, 8U },
            { { 1,0,4,0, 0,0,0 }, 7U },
        };
        for (n = 0U; n < sizeof(cases) / sizeof(cases[0]); ++n) {
            memcpy(copy, "SSWS\x01\x00\x00\x00", 8U);
            memcpy(copy + 16, cases[n].bytes, cases[n].length);
            copy[8] = (uint8_t)cases[n].length; copy[9] = 0U; copy[10] = 0U; copy[11] = 0U;
            crc = starstruck_user_data_crc32(copy + 16, cases[n].length);
            copy[12] = (uint8_t)crc; copy[13] = (uint8_t)(crc >> 8);
            copy[14] = (uint8_t)(crc >> 16); copy[15] = (uint8_t)(crc >> 24);
            assert(!starstruck_wraith_store_check(copy, 16U + cases[n].length));
        }
        /* A list longer than 4096 bytes, sealed. */
        memset(copy + 16, 0, 4U + 4U + STARSTRUCK_WRAITH_LIST_MAX + 1U);
        copy[16] = 1U;
        copy[18] = (uint8_t)(4U + STARSTRUCK_WRAITH_LIST_MAX + 1U);
        copy[19] = (uint8_t)((4U + STARSTRUCK_WRAITH_LIST_MAX + 1U) >> 8);
        {
            size_t body_length = 4U + 4U + STARSTRUCK_WRAITH_LIST_MAX + 1U;
            copy[8] = (uint8_t)body_length; copy[9] = (uint8_t)(body_length >> 8);
            crc = starstruck_user_data_crc32(copy + 16, body_length);
            copy[12] = (uint8_t)crc; copy[13] = (uint8_t)(crc >> 8);
            copy[14] = (uint8_t)(crc >> 16); copy[15] = (uint8_t)(crc >> 24);
            assert(!starstruck_wraith_store_check(copy, 16U + body_length));
        }
    }
}

static void fills_up_without_breaking(void)
{
    uint8_t list[STARSTRUCK_WRAITH_LIST_MAX];
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    uint32_t n;

    memset(list, 0x33, sizeof(list));
    for (n = 0U; n < STARSTRUCK_WRAITH_LISTS; ++n) {
        length = starstruck_wraith_store_put(store, length, sizeof(store),
            STARSTRUCK_WRAITH_SECTION_LIST, n, list, sizeof(list));
        assert(length != 0U && starstruck_wraith_store_check(store, length));
    }
    /* All four lists at their largest fit with room to spare. */
    assert(length <= STARSTRUCK_WRAITH_STORE_MAX);
}

static void quarantine_items(void)
{
    static const uint8_t mask_key[16] = {
        0x5a, 0xc3, 0x96, 0x3c, 0xa5, 0x69, 0xf0, 0x0f,
        0x87, 0x78, 0xe1, 0x1e, 0xd2, 0x2d, 0xb4, 0x4b
    };
    uint8_t record[STARSTRUCK_WRAITH_RECORD_MAX];
    uint8_t content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    uint8_t back[STARSTRUCK_VFS_CONTENT_CAPACITY];
    struct starstruck_wraith_quarantine_view view;
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    size_t i, before;

    memset(record, 0, sizeof(record));
    memcpy(record, "SSWQ", 4U);
    for (i = 0U; i < sizeof(content); ++i)
        content[i] = (uint8_t)(i * 7U);
    assert(starstruck_wraith_quarantine_next_item(store, length) == 1U);

    length = starstruck_wraith_quarantine_append(store, length, sizeof(store),
        STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE, 42U, "/home/Downloads/bad.exe",
        record, sizeof(record), content, sizeof(content));
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    assert(starstruck_wraith_quarantine_next_item(store, length) == 2U);
    length = starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 43U,
        "/x", 0, 0U, (const uint8_t *)"ab", 2U);
    assert(length != 0U && starstruck_wraith_store_check(store, length));
    assert(starstruck_wraith_quarantine_next_item(store, length) == 3U);

    /* Read back: path, record exact, bytes masked with quarantine.rs's key. */
    assert(starstruck_wraith_quarantine_find(store, length, 1U, &view));
    assert(view.item == 1U && view.file_id == 42U);
    assert(view.flags == STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE);
    assert(view.path_length == strlen("/home/Downloads/bad.exe"));
    assert(memcmp(view.path, "/home/Downloads/bad.exe", view.path_length) == 0);
    assert(view.record_length == sizeof(record) && memcmp(view.record, record, sizeof(record)) == 0);
    assert(view.size == sizeof(content));
    for (i = 0U; i < sizeof(content); ++i)
        assert(view.masked[i] == (uint8_t)(content[i] ^ mask_key[i % 16U]));
    memcpy(back, view.masked, view.size);
    starstruck_wraith_mask(back, view.size, 0U);
    assert(memcmp(back, content, sizeof(content)) == 0);
    /* Masking in pieces matches masking whole. */
    memcpy(back, content, sizeof(content));
    starstruck_wraith_mask(back, 5U, 0U);
    starstruck_wraith_mask(back + 5U, sizeof(content) - 5U, 5U);
    assert(memcmp(back, view.masked, sizeof(content)) == 0);

    assert(starstruck_wraith_quarantine_at(store, length, 0U, &view) && view.item == 1U);
    assert(starstruck_wraith_quarantine_at(store, length, 1U, &view) && view.item == 2U);
    assert(view.size == 2U && view.record_length == 0U && view.flags == 0U);
    assert(!starstruck_wraith_quarantine_at(store, length, 2U, &view));
    assert(!starstruck_wraith_quarantine_find(store, length, 3U, &view));

    /* Removing an item never lowers the counter, so numbers are not reused. */
    length = starstruck_wraith_store_remove(store, length, STARSTRUCK_WRAITH_SECTION_QUARANTINE, 1U);
    assert(starstruck_wraith_store_check(store, length));
    assert(!starstruck_wraith_quarantine_find(store, length, 1U, &view));
    assert(starstruck_wraith_quarantine_at(store, length, 0U, &view) && view.item == 2U);
    length = starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 44U,
        "/y", 0, 0U, 0, 0U);
    assert(length != 0U && starstruck_wraith_quarantine_find(store, length, 3U, &view));

    /* Bad arguments and a full store change nothing. */
    memcpy(copy, store, length);
    before = length;
    assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0x02U, 1U,
        "/a", 0, 0U, 0, 0U) == 0U);
    assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 1U,
        "relative", 0, 0U, 0, 0U) == 0U);
    assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 1U,
        "", 0, 0U, 0, 0U) == 0U);
    assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 1U,
        "/a", record, STARSTRUCK_WRAITH_RECORD_MAX + 1U, 0, 0U) == 0U);
    assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 1U,
        "/a", 0, 0U, content, STARSTRUCK_VFS_CONTENT_CAPACITY + 1U) == 0U);
    assert(starstruck_wraith_quarantine_append(store, length, length + 20U, 0U, 1U,
        "/a", 0, 0U, content, 64U) == 0U);
    {
        char long_path[STARSTRUCK_VFS_PATH_CAPACITY + 1U];
        memset(long_path, 'p', sizeof(long_path));
        long_path[0] = '/';
        long_path[STARSTRUCK_VFS_PATH_CAPACITY] = '\0';
        assert(starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 1U,
            long_path, 0, 0U, 0, 0U) == 0U);
    }
    assert(length == before && memcmp(copy, store, length) == 0);

    /* The store fills up, and every state on the way is valid. */
    length = starstruck_wraith_store_empty(store, sizeof(store));
    for (i = 0U;; ++i) {
        size_t next = starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U,
            (uint32_t)i, "/home/Downloads/big.bin", record, sizeof(record), content,
            sizeof(content));
        if (next == 0U)
            break;
        length = next;
        assert(starstruck_wraith_store_check(store, length));
    }
    assert(i >= 20U);
}

/* Damaged items, counters and numbering are refused. */
static void quarantine_damage(void)
{
    struct starstruck_wraith_quarantine_view view;
    size_t length = starstruck_wraith_store_empty(store, sizeof(store));
    size_t item_at = STARSTRUCK_WRAITH_STORE_HEADER_SIZE;
    size_t value_at = item_at + 8U;

    length = starstruck_wraith_quarantine_append(store, length, sizeof(store), 0U, 7U,
        "/f.txt", (const uint8_t *)"rec", 3U, (const uint8_t *)"data", 4U);
    assert(length != 0U);
    struct { size_t offset; uint8_t value; } bad[] = {
        { item_at + 4U, 0U },          /* item 0 */
        { item_at + 4U, 9U },          /* item at or above the counter */
        { value_at, 0x80U },           /* unknown flag */
        { value_at + 1U, 0U },         /* empty path */
        { value_at + 1U, 7U },         /* path length that does not add up */
        { value_at + 2U, 4U },         /* record length that does not add up */
        { value_at + 4U, 5U },         /* size that does not add up */
        { value_at + 10U, 'f' },       /* path not starting with '/' */
    };
    size_t n;
    for (n = 0U; n < sizeof(bad) / sizeof(bad[0]); ++n) {
        uint32_t crc;
        memcpy(copy, store, length);
        copy[bad[n].offset] = bad[n].value;
        crc = starstruck_user_data_crc32(copy + 16, length - 16U);
        copy[12] = (uint8_t)crc; copy[13] = (uint8_t)(crc >> 8);
        copy[14] = (uint8_t)(crc >> 16); copy[15] = (uint8_t)(crc >> 24);
        assert(!starstruck_wraith_store_check(copy, length));
    }
    /* An item with no counter section. */
    length = starstruck_wraith_store_remove(store, length, STARSTRUCK_WRAITH_SECTION_COUNTER, 0U);
    assert(!starstruck_wraith_store_check(store, length));
    (void)view;
}

int main(void)
{
    empty_store();
    lists_put_replace_remove();
    unknown_sections_are_kept();
    damage_is_refused();
    fills_up_without_breaking();
    quarantine_items();
    quarantine_damage();
    puts("WRAITH store format tests passed");
    return 0;
}
