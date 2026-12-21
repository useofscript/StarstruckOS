#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "user_data.h"
#include "vfs.h"

static uint8_t buffer[STARSTRUCK_USER_DATA_MAX];
static uint8_t copy[STARSTRUCK_USER_DATA_MAX];

static struct starstruck_user_settings default_settings(void)
{
    struct starstruck_user_settings settings;
    memset(&settings, 0, sizeof(settings));
    settings.privacy_count = 4U;
    settings.privacy[3] = 1U;
    settings.diagnostic_history_days = 14U;
    return settings;
}

static void read_text(const struct starstruck_vfs *fs, const char *path, const char *expected)
{
    char text[STARSTRUCK_VFS_CONTENT_CAPACITY + 1U];
    size_t length = 0U;
    assert(starstruck_vfs_read_file(fs, path, text, sizeof(text), &length));
    assert(length == strlen(expected));
    assert(memcmp(text, expected, length) == 0);
}

/* Same items, same tree, same contents, whatever slots they sit in. */
static void same_listing(const struct starstruck_vfs *a, const struct starstruck_vfs *b,
                         const char *path)
{
    struct starstruck_vfs_entry ea[STARSTRUCK_VFS_MAX_NODES];
    struct starstruck_vfs_entry eb[STARSTRUCK_VFS_MAX_NODES];
    size_t ca = 0U, cb = 0U, i, j;

    assert(starstruck_vfs_list_directory(a, path, ea, STARSTRUCK_VFS_MAX_NODES, &ca));
    assert(starstruck_vfs_list_directory(b, path, eb, STARSTRUCK_VFS_MAX_NODES, &cb));
    assert(ca == cb);
    for (i = 0U; i < ca; ++i) {
        char child[STARSTRUCK_VFS_PATH_CAPACITY];
        int found = 0;
        for (j = 0U; j < cb; ++j) {
            if (strcmp(ea[i].name, eb[j].name) == 0) {
                assert(ea[i].type == eb[j].type && ea[i].size == eb[j].size);
                found = 1;
            }
        }
        assert(found);
        snprintf(child, sizeof(child), "%s%s%s", path, strcmp(path, "/") == 0 ? "" : "/",
            ea[i].name);
        if (ea[i].type == STARSTRUCK_VFS_DIRECTORY) {
            same_listing(a, b, child);
        } else {
            char ta[STARSTRUCK_VFS_CONTENT_CAPACITY], tb[STARSTRUCK_VFS_CONTENT_CAPACITY];
            size_t la, lb;
            assert(starstruck_vfs_read_file(a, child, ta, sizeof(ta), &la));
            assert(starstruck_vfs_read_file(b, child, tb, sizeof(tb), &lb));
            assert(la == lb && memcmp(ta, tb, la) == 0);
        }
    }
}

static void round_trip(void)
{
    struct starstruck_vfs fs, back;
    struct starstruck_user_settings settings = default_settings();
    struct starstruck_user_settings loaded = default_settings();
    char full[STARSTRUCK_VFS_CONTENT_CAPACITY];
    size_t length;

    assert(starstruck_vfs_init(&fs));
    assert(starstruck_vfs_create_directory(&fs, "/home", "Projects"));
    assert(starstruck_vfs_create_file(&fs, "/home/Projects", "plan.txt"));
    assert(starstruck_vfs_write_file(&fs, "/home/Projects/plan.txt", "Ship it", 7U));
    assert(starstruck_vfs_create_file(&fs, "/", "note1.txt"));
    memset(full, 'z', sizeof(full));
    assert(starstruck_vfs_write_file(&fs, "/note1.txt", full, sizeof(full)));
    /* Free a low slot, then fill it with a child of a later folder, so a
     * child sits in a lower slot than its parent. */
    assert(starstruck_vfs_delete(&fs, "/apps"));
    assert(starstruck_vfs_create_file(&fs, "/home/Projects", "late.txt"));
    settings.privacy[0] = 1U;
    settings.privacy[3] = 0U;
    settings.diagnostic_history_days = 30U;

    length = starstruck_user_data_encode(&fs, &settings, buffer, sizeof(buffer));
    assert(length > STARSTRUCK_USER_DATA_HEADER_SIZE);
    assert(memcmp(buffer, "SSUD", 4U) == 0);

    assert(starstruck_vfs_init(&back));
    {
        uint32_t generation = back.generation;
        assert(starstruck_user_data_decode(buffer, length, &back, &loaded));
        assert(back.generation != generation);
    }
    same_listing(&fs, &back, "/");
    read_text(&back, "/home/Projects/plan.txt", "Ship it");
    assert(!starstruck_vfs_list_directory(&back, "/apps", 0, 0U, &length));
    assert(loaded.privacy[0] == 1U && loaded.privacy[3] == 0U);
    assert(loaded.diagnostic_history_days == 30U);
    /* The loaded tree takes changes like any other. */
    assert(starstruck_vfs_create_file(&back, "/home/Projects", "more.txt"));
    assert(!starstruck_vfs_create_file(&back, "/home/Projects", "plan.txt"));
}

static void full_file_system_fits(void)
{
    struct starstruck_vfs fs, back;
    struct starstruck_user_settings settings = default_settings();
    char content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    size_t length;
    unsigned int i;

    assert(starstruck_vfs_init(&fs));
    memset(content, 'q', sizeof(content));
    for (i = 0U; fs.count < STARSTRUCK_VFS_MAX_NODES; ++i) {
        snprintf(name, sizeof(name), "a-very-long-file-name-%09u", i);
        assert(strlen(name) == STARSTRUCK_VFS_NAME_CAPACITY - 1U);
        assert(starstruck_vfs_create_file(&fs, "/home", name));
        snprintf(path, sizeof(path), "/home/%s", name);
        assert(starstruck_vfs_write_file(&fs, path, content, sizeof(content)));
    }
    length = starstruck_user_data_encode(&fs, &settings, buffer, sizeof(buffer));
    assert(length != 0U && length <= STARSTRUCK_USER_DATA_MAX);
    assert(starstruck_vfs_init(&back));
    assert(starstruck_user_data_decode(buffer, length, &back, &settings));
    assert(back.count == STARSTRUCK_VFS_MAX_NODES);
    same_listing(&fs, &back, "/");
    /* Too small a buffer gets nothing. */
    assert(starstruck_user_data_encode(&fs, &settings, buffer, length - 1U) == 0U);
}

static void damaged_saves_are_refused_whole(void)
{
    struct starstruck_vfs fs, target, before;
    struct starstruck_user_settings settings = default_settings();
    struct starstruck_user_settings loaded, loaded_before;
    size_t length, i;

    assert(starstruck_vfs_init(&fs));
    assert(starstruck_vfs_create_file(&fs, "/home", "a.txt"));
    assert(starstruck_vfs_write_file(&fs, "/home/a.txt", "abc", 3U));
    length = starstruck_user_data_encode(&fs, &settings, buffer, sizeof(buffer));
    assert(length != 0U);

    assert(starstruck_vfs_init(&target));
    assert(starstruck_vfs_create_file(&target, "/", "mine.txt"));
    before = target;
    loaded = default_settings();
    loaded_before = loaded;

    /* Every single flipped byte, and every cut, is caught. */
    for (i = 0U; i < length; ++i) {
        memcpy(copy, buffer, length);
        copy[i] ^= 0x5AU;
        assert(!starstruck_user_data_decode(copy, length, &target, &loaded));
        assert(starstruck_user_data_decode(copy, i, &target, &loaded) == 0);
    }
    assert(memcmp(&target, &before, sizeof(target)) == 0);
    assert(memcmp(&loaded, &loaded_before, sizeof(loaded)) == 0);
    assert(!starstruck_user_data_decode(0, length, &target, &loaded));
    assert(!starstruck_user_data_decode(buffer, length, 0, &loaded));
    assert(!starstruck_user_data_decode(buffer, length, &target, 0));
}

/* Hand-built saves with a correct checksum but wrong contents. */
static size_t seal(uint8_t *data, size_t body_length)
{
    uint32_t crc = starstruck_user_data_crc32(data + 16, body_length);
    memcpy(data, "SSUD", 4U);
    data[4] = 1U; data[5] = 0U; data[6] = 0U; data[7] = 0U;
    data[8] = (uint8_t)body_length; data[9] = (uint8_t)(body_length >> 8);
    data[10] = 0U; data[11] = 0U;
    data[12] = (uint8_t)crc; data[13] = (uint8_t)(crc >> 8);
    data[14] = (uint8_t)(crc >> 16); data[15] = (uint8_t)(crc >> 24);
    return 16U + body_length;
}

/* One files section holding `items` (already laid out). */
static size_t files_save(const uint8_t *items, size_t items_length, uint16_t count)
{
    uint8_t *body = copy + 16;
    body[0] = 1U; body[1] = 0U;
    body[2] = (uint8_t)(items_length + 2U); body[3] = (uint8_t)((items_length + 2U) >> 8);
    body[4] = (uint8_t)count; body[5] = (uint8_t)(count >> 8);
    memcpy(body + 6, items, items_length);
    return seal(copy, 6U + items_length);
}

static void wrong_contents_are_refused(void)
{
    struct starstruck_vfs target, before;
    struct starstruck_user_settings loaded = default_settings();
    /* parent, type, name length, size (2), name. */
    static const uint8_t ok[] = { 0,0, 1, 1, 0,0, 'd',  1,0, 2, 1, 1,0, 'f', 'x' };
    static const uint8_t forward_parent[] = { 2,0, 2, 1, 0,0, 'f',  0,0, 1, 1, 0,0, 'd' };
    static const uint8_t file_parent[] = { 0,0, 2, 1, 0,0, 'f',  1,0, 2, 1, 0,0, 'g' };
    static const uint8_t own_parent[] = { 1,0, 1, 1, 0,0, 'd' };
    static const uint8_t twice[] = { 0,0, 2, 1, 0,0, 'f',  0,0, 1, 1, 0,0, 'f' };
    static const uint8_t slash[] = { 0,0, 2, 3, 0,0, 'a', '/', 'b' };
    static const uint8_t dots[] = { 0,0, 1, 2, 0,0, '.', '.' };
    static const uint8_t no_name[] = { 0,0, 2, 0, 0,0 };
    static const uint8_t dir_size[] = { 0,0, 1, 1, 1,0, 'd', 'x' };
    static const uint8_t bad_type[] = { 0,0, 3, 1, 0,0, 'd' };
    static const uint8_t too_big[] = { 0,0, 2, 1, 1,1, 'f' };
    static const uint8_t trailing[] = { 0,0, 1, 1, 0,0, 'd', 0 };
    struct { const uint8_t *items; size_t length; uint16_t count; } cases[] = {
        { forward_parent, sizeof(forward_parent), 2U },
        { file_parent, sizeof(file_parent), 2U },
        { own_parent, sizeof(own_parent), 1U },
        { twice, sizeof(twice), 2U },
        { slash, sizeof(slash), 1U },
        { dots, sizeof(dots), 1U },
        { no_name, sizeof(no_name), 1U },
        { dir_size, sizeof(dir_size), 1U },
        { bad_type, sizeof(bad_type), 1U },
        { too_big, sizeof(too_big), 1U },
        { trailing, sizeof(trailing), 1U },
        { ok, sizeof(ok), 1U },      /* count says fewer items than there are */
        { ok, sizeof(ok), 3U },      /* or more */
        { ok, sizeof(ok), 64U },     /* or more than the file system holds */
    };
    size_t i, length;

    assert(starstruck_vfs_init(&target));
    before = target;
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        length = files_save(cases[i].items, cases[i].length, cases[i].count);
        if (starstruck_user_data_decode(copy, length, &target, &loaded)) {
            printf("case %zu was accepted\n", i);
            assert(0);
        }
    }
    assert(memcmp(&target, &before, sizeof(target)) == 0);

    /* The good one loads: a folder d holding the file f. */
    length = files_save(ok, sizeof(ok), 2U);
    assert(starstruck_user_data_decode(copy, length, &target, &loaded));
    read_text(&target, "/d/f", "x");
    assert(target.count == 3U);

    /* Unknown sections are skipped; two files sections are not allowed. */
    {
        uint8_t *body = copy + 16;
        body[0] = 9U; body[1] = 0U; body[2] = 2U; body[3] = 0U; body[4] = 7U; body[5] = 7U;
        length = seal(copy, 6U);
        assert(starstruck_user_data_decode(copy, length, &target, &loaded));
        read_text(&target, "/d/f", "x");
        body[0] = 1U; body[1] = 0U; body[2] = 2U; body[3] = 0U; body[4] = 0U; body[5] = 0U;
        memcpy(body + 6, body, 6U);
        length = seal(copy, 12U);
        assert(!starstruck_user_data_decode(copy, length, &target, &loaded));
    }

    /* Settings: switches are 0 or 1, the days are not 0, a shorter list
     * keeps the rest of the caller's values. */
    {
        uint8_t *body = copy + 16;
        static const uint8_t bad_switch[] = { 2, 0, 4, 0,  2, 1, 2, 14 };
        static const uint8_t no_days[] = { 2, 0, 4, 0,  2, 1, 1, 0 };
        static const uint8_t short_list[] = { 2, 0, 4, 0,  2, 1, 1, 9 };
        memcpy(body, bad_switch, sizeof(bad_switch));
        assert(!starstruck_user_data_decode(copy, seal(copy, 8U), &target, &loaded));
        memcpy(body, no_days, sizeof(no_days));
        assert(!starstruck_user_data_decode(copy, seal(copy, 8U), &target, &loaded));
        memcpy(body, short_list, sizeof(short_list));
        loaded = default_settings();
        assert(starstruck_user_data_decode(copy, seal(copy, 8U), &target, &loaded));
        assert(loaded.privacy[0] == 1U && loaded.privacy[1] == 1U);
        assert(loaded.privacy[2] == 0U && loaded.privacy[3] == 1U);
        assert(loaded.diagnostic_history_days == 9U);
        /* No files section: the files stay as they were. */
        read_text(&target, "/d/f", "x");
    }
}

static void crc_matches_zlib(void)
{
    assert(starstruck_user_data_crc32((const uint8_t *)"123456789", 9U) == 0xCBF43926U);
    assert(starstruck_user_data_crc32((const uint8_t *)"", 0U) == 0U);
}

int main(void)
{
    crc_matches_zlib();
    round_trip();
    full_file_system_fits();
    damaged_saves_are_refused_whole();
    wrong_contents_are_refused();
    puts("user data tests passed");
    return 0;
}
