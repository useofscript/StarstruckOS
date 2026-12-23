#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "vfs.h"

/* WRAITH's file facts: ids, the change counter and the "from outside" mark. */
static void file_facts(void)
{
    static struct starstruck_vfs fs;
    struct starstruck_vfs_facts facts, other;
    char buffer[8];
    size_t length;
    uint32_t generation, id;

    assert(starstruck_vfs_init(&fs));
    assert(starstruck_vfs_facts(&fs, "/", &facts));
    assert(facts.id == 0U && facts.type == STARSTRUCK_VFS_DIRECTORY);
    assert(starstruck_vfs_facts(&fs, "/welcome.txt", &facts));
    assert(facts.id != 0U && facts.from_outside == 0U && facts.type == STARSTRUCK_VFS_FILE);
    assert(starstruck_vfs_facts(&fs, "/home", &other));
    assert(other.id != 0U && other.id != facts.id && other.changes == 0U);
    assert(!starstruck_vfs_facts(&fs, "/missing", &facts));
    assert(!starstruck_vfs_facts(&fs, "/", 0));

    /* Every write counts, also writing the same bytes again. */
    assert(starstruck_vfs_create_file(&fs, "/home", "a.txt"));
    assert(starstruck_vfs_facts(&fs, "/home/a.txt", &facts));
    id = facts.id;
    assert(facts.changes == 0U);
    assert(starstruck_vfs_write_file(&fs, "/home/a.txt", "one", 3U));
    assert(starstruck_vfs_write_file(&fs, "/home/a.txt", "one", 3U));
    assert(starstruck_vfs_facts(&fs, "/home/a.txt", &facts));
    assert(facts.id == id && facts.changes == 2U);
    /* A refused write does not count. */
    assert(!starstruck_vfs_write_file(&fs, "/home/a.txt", "x", STARSTRUCK_VFS_CONTENT_CAPACITY + 1U));
    assert(starstruck_vfs_facts(&fs, "/home/a.txt", &facts) && facts.changes == 2U);

    /* The mark: set by the store, kept by writes, renames and copies. */
    generation = fs.generation;
    assert(starstruck_vfs_mark_from_outside(&fs, "/home/a.txt"));
    assert(fs.generation == generation + 1U);
    assert(starstruck_vfs_mark_from_outside(&fs, "/home/a.txt"));
    assert(fs.generation == generation + 1U);
    assert(!starstruck_vfs_mark_from_outside(&fs, "/home"));
    assert(!starstruck_vfs_mark_from_outside(&fs, "/"));
    assert(!starstruck_vfs_mark_from_outside(&fs, "/missing"));
    assert(starstruck_vfs_write_file(&fs, "/home/a.txt", "two", 3U));
    assert(starstruck_vfs_rename(&fs, "/home/a.txt", "b.txt"));
    assert(starstruck_vfs_facts(&fs, "/home/b.txt", &facts));
    assert(facts.id == id && facts.from_outside == 1U && facts.changes == 3U);
    assert(starstruck_vfs_copy_file(&fs, "/home/b.txt", "/", "copy.txt"));
    assert(starstruck_vfs_facts(&fs, "/copy.txt", &other));
    assert(other.from_outside == 1U && other.id != id && other.changes == 0U);
    assert(starstruck_vfs_read_file(&fs, "/copy.txt", buffer, sizeof(buffer), &length));
    assert(length == 3U && memcmp(buffer, "two", 3U) == 0);
    assert(!starstruck_vfs_copy_file(&fs, "/home/b.txt", "/", "copy.txt"));
    assert(!starstruck_vfs_copy_file(&fs, "/home", "/", "folder-copy"));
    assert(!starstruck_vfs_copy_file(&fs, "/missing", "/", "x"));
    assert(!starstruck_vfs_copy_file(&fs, "/home/b.txt", "/welcome.txt", "x"));
    /* An unmarked file copies unmarked. */
    assert(starstruck_vfs_copy_file(&fs, "/welcome.txt", "/home", "w.txt"));
    assert(starstruck_vfs_facts(&fs, "/home/w.txt", &other) && other.from_outside == 0U);

    /* Ids are never given again, even when a slot is. */
    assert(starstruck_vfs_delete(&fs, "/home/b.txt"));
    assert(starstruck_vfs_create_file(&fs, "/home", "b.txt"));
    assert(starstruck_vfs_facts(&fs, "/home/b.txt", &facts));
    assert(facts.id != id && facts.id > id && facts.from_outside == 0U && facts.changes == 0U);

    /* Out of ids: new items are refused rather than reusing one. */
    fs.next_id = UINT32_MAX;
    assert(!starstruck_vfs_create_file(&fs, "/", "late.txt"));
    assert(!starstruck_vfs_copy_file(&fs, "/copy.txt", "/", "late.txt"));
}

/* The Downloads folder: files made there are from outside and leave notices. */
static void downloads(void)
{
    static struct starstruck_vfs fs;
    struct starstruck_vfs_notice notice;
    struct starstruck_vfs_facts facts;
    char name[16];
    uint32_t i, first_id;

    assert(starstruck_vfs_init(&fs));
    assert(starstruck_vfs_facts(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, &facts));
    assert(facts.type == STARSTRUCK_VFS_DIRECTORY && facts.from_outside == 0U);
    assert(fs.generation == 0U);
    assert(!starstruck_vfs_downloads_next(&fs, &notice));

    /* A new file: marked, one notice; writes before it is read add none. */
    assert(starstruck_vfs_create_file(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, "game.exe"));
    assert(starstruck_vfs_facts(&fs, "/home/Downloads/game.exe", &facts));
    assert(facts.from_outside == 1U);
    first_id = facts.id;
    assert(starstruck_vfs_write_file(&fs, "/home/Downloads/game.exe", "MZ", 2U));
    assert(starstruck_vfs_write_file(&fs, "/home/Downloads/game.exe", "MZ!!", 4U));
    assert(starstruck_vfs_rename(&fs, "/home/Downloads/game.exe", "game2.exe"));
    assert(starstruck_vfs_downloads_next(&fs, &notice));
    assert(notice.id == first_id && notice.changes == 2U && notice.size == 4U);
    assert(notice.dropped == 0U && strcmp(notice.name, "game2.exe") == 0);
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    /* Written again after the notice was read: a new notice. */
    assert(starstruck_vfs_write_file(&fs, "/home/Downloads/game2.exe", "x", 1U));
    assert(starstruck_vfs_downloads_next(&fs, &notice));
    assert(notice.id == first_id && notice.changes == 3U);

    /* Files elsewhere: no mark, no notice. A copy into Downloads: both. */
    assert(starstruck_vfs_create_file(&fs, "/home", "mine.txt"));
    assert(starstruck_vfs_write_file(&fs, "/home/mine.txt", "hi", 2U));
    assert(starstruck_vfs_facts(&fs, "/home/mine.txt", &facts) && facts.from_outside == 0U);
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    assert(starstruck_vfs_copy_file(&fs, "/home/mine.txt", STARSTRUCK_VFS_DOWNLOADS_PATH,
        "mine-copy.txt"));
    assert(starstruck_vfs_facts(&fs, "/home/Downloads/mine-copy.txt", &facts));
    assert(facts.from_outside == 1U);
    assert(starstruck_vfs_downloads_next(&fs, &notice) && notice.id == facts.id);
    /* Folders made in Downloads are not marked and leave no notice. */
    assert(starstruck_vfs_create_directory(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, "unpacked"));
    assert(starstruck_vfs_facts(&fs, "/home/Downloads/unpacked", &facts));
    assert(facts.from_outside == 0U);
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    /* Files in a folder inside Downloads are not in Downloads itself. */
    assert(starstruck_vfs_create_file(&fs, "/home/Downloads/unpacked", "a.txt"));
    assert(!starstruck_vfs_downloads_next(&fs, &notice));

    /* Deleted before the notice was read: skipped. */
    assert(starstruck_vfs_create_file(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, "gone.bin"));
    assert(starstruck_vfs_delete(&fs, "/home/Downloads/gone.bin"));
    assert(!starstruck_vfs_downloads_next(&fs, &notice));

    /* A full queue counts what it drops, and says so with the next notice. */
    for (i = 0U; i < STARSTRUCK_VFS_NOTICE_SLOTS + 3U; ++i) {
        snprintf(name, sizeof(name), "f%u.bin", (unsigned int)i);
        assert(starstruck_vfs_create_file(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, name));
    }
    assert(starstruck_vfs_downloads_next(&fs, &notice));
    assert(strcmp(notice.name, "f0.bin") == 0 && notice.dropped == 3U);
    for (i = 1U; i < STARSTRUCK_VFS_NOTICE_SLOTS; ++i) {
        assert(starstruck_vfs_downloads_next(&fs, &notice));
        assert(notice.dropped == 0U);
    }
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    /* Drops with every queued file gone: one notice with only the count. */
    for (i = 0U; i < STARSTRUCK_VFS_NOTICE_SLOTS + 1U; ++i) {
        snprintf(name, sizeof(name), "g%u.bin", (unsigned int)i);
        assert(starstruck_vfs_create_file(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, name));
    }
    for (i = 0U; i < STARSTRUCK_VFS_NOTICE_SLOTS + 1U; ++i) {
        char path[48];
        snprintf(path, sizeof(path), "/home/Downloads/g%u.bin", (unsigned int)i);
        assert(starstruck_vfs_delete(&fs, path));
    }
    assert(starstruck_vfs_downloads_next(&fs, &notice));
    assert(notice.id == 0U && notice.dropped == 1U && notice.name[0] == '\0');
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    assert(!starstruck_vfs_downloads_next(&fs, 0));
    assert(!starstruck_vfs_downloads_next(0, &notice));

    /* No Downloads folder (an old save): nothing marked; ensure makes it. */
    assert(starstruck_vfs_delete(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH));
    assert(starstruck_vfs_create_file(&fs, "/home", "plain.bin"));
    assert(starstruck_vfs_facts(&fs, "/home/plain.bin", &facts) && facts.from_outside == 0U);
    assert(!starstruck_vfs_downloads_next(&fs, &notice));
    assert(starstruck_vfs_ensure_downloads(&fs));
    assert(starstruck_vfs_ensure_downloads(&fs));
    assert(starstruck_vfs_create_file(&fs, STARSTRUCK_VFS_DOWNLOADS_PATH, "new.bin"));
    assert(starstruck_vfs_downloads_next(&fs, &notice) && strcmp(notice.name, "new.bin") == 0);
}

int main(void)
{
    struct starstruck_vfs fs;
    struct starstruck_vfs_entry entries[8];
    char buffer[STARSTRUCK_VFS_CONTENT_CAPACITY + 1U];
    size_t count, length;

    assert(starstruck_vfs_init(&fs));
    assert(fs.count == 7U);
    /* Changes count up; refused ones and reads do not. */
    assert(fs.generation == 0U);
    assert(starstruck_vfs_create_file(&fs, "/", "counted.txt"));
    assert(fs.generation == 1U);
    assert(!starstruck_vfs_create_file(&fs, "/", "counted.txt"));
    assert(starstruck_vfs_write_file(&fs, "/counted.txt", "x", 1U));
    assert(starstruck_vfs_rename(&fs, "/counted.txt", "renamed.txt"));
    assert(starstruck_vfs_read_file(&fs, "/renamed.txt", buffer, sizeof(buffer), &length));
    assert(starstruck_vfs_delete(&fs, "/renamed.txt"));
    assert(!starstruck_vfs_delete(&fs, "/renamed.txt"));
    assert(fs.generation == 4U);
    assert(starstruck_vfs_list_directory(
        &fs, "/", entries, 8U, &count));
    assert(count == 4U);
    assert(entries[0].type == STARSTRUCK_VFS_DIRECTORY);
    assert(entries[3].type == STARSTRUCK_VFS_FILE);

    assert(starstruck_vfs_read_file(
        &fs, "/welcome.txt", buffer, sizeof(buffer), &length));
    assert(length == 23U);
    assert(buffer[length] == '\0');

    assert(starstruck_vfs_create_directory(&fs, "/home", "documents"));
    assert(starstruck_vfs_create_file(&fs, "/home/documents", "notes.txt"));
    assert(starstruck_vfs_write_file(
        &fs, "/home/documents/notes.txt", "hello vfs", 9U));
    assert(starstruck_vfs_read_file(
        &fs, "/home/documents/notes.txt", buffer, sizeof(buffer), &length));
    assert(length == 9U && buffer[0] == 'h' && buffer[8] == 's');

    assert(starstruck_vfs_list_directory(
        &fs, "/home/./documents/..", entries, 8U, &count));
    /* Downloads and documents. */
    assert(count == 2U && entries[0].type == STARSTRUCK_VFS_DIRECTORY &&
        entries[1].type == STARSTRUCK_VFS_DIRECTORY);
    assert(starstruck_vfs_list_directory(
        &fs, "/home/documents", entries, 8U, &count));
    assert(count == 1U && entries[0].type == STARSTRUCK_VFS_FILE);
    assert(starstruck_vfs_list_directory(
        &fs, "//home///", entries, 8U, &count));
    assert(count == 2U);
    assert(!starstruck_vfs_read_file(
        &fs, "/welcome.txt/", buffer, sizeof(buffer), &length));

    assert(!starstruck_vfs_create_file(&fs, "/missing", "bad"));
    assert(!starstruck_vfs_create_file(&fs, "/", "welcome.txt"));
    assert(!starstruck_vfs_create_file(&fs, "/", "../bad"));
    assert(!starstruck_vfs_create_file(&fs, "/", "bad/name"));
    assert(!starstruck_vfs_write_file(&fs, "/home", "x", 1U));
    assert(!starstruck_vfs_write_file(
        &fs, "/home/documents/notes.txt", buffer, 257U));
    assert(!starstruck_vfs_read_file(
        &fs, "/home/documents/notes.txt", buffer, 2U, &length));
    assert(length == 9U);
    assert(!starstruck_vfs_list_directory(
        &fs, "/welcome.txt", entries, 8U, &count));
    assert(!starstruck_vfs_list_directory(
        &fs, "/", entries, 1U, &count));
    assert(count == 4U);
    assert(!starstruck_vfs_list_directory(&fs, "/", 0, 8U, &count));
    assert(!starstruck_vfs_read_file(&fs, "/", buffer, sizeof(buffer), &length));
    assert(!starstruck_vfs_read_file(
        &fs, "welcome.txt", buffer, sizeof(buffer), &length));
    assert(!starstruck_vfs_read_file(
        &fs, "/welcome.txt/..", buffer, sizeof(buffer), &length));
    assert(!starstruck_vfs_create_file(&fs, "/", "name-that-is-definitely-too-long-123"));
    assert(!starstruck_vfs_init(0));

    /* Fixed node capacity rejects new entries without corrupting the tree. */
    while (fs.count < STARSTRUCK_VFS_MAX_NODES) {
        char name[4];
        unsigned int value = fs.count;
        name[0] = 'f';
        name[1] = (char)('0' + value / 10U);
        name[2] = (char)('0' + value % 10U);
        name[3] = '\0';
        assert(starstruck_vfs_create_file(&fs, "/", name));
    }
    assert(!starstruck_vfs_create_file(&fs, "/", "overflow"));
    assert(starstruck_vfs_list_directory(
        &fs, "/", entries, 8U, &count) == 0);
    assert(count == STARSTRUCK_VFS_MAX_NODES - 5U);

    /* Rename preserves file contents; delete removes a subtree and frees slots. */
    assert(starstruck_vfs_rename(&fs, "/f63", "renamed.txt"));
    assert(starstruck_vfs_read_file(
        &fs, "/renamed.txt", buffer, sizeof(buffer), &length));
    assert(length == 0U);
    assert(!starstruck_vfs_rename(&fs, "/renamed.txt", "f62"));
    assert(!starstruck_vfs_rename(&fs, "/", "root-name"));
    assert(!starstruck_vfs_rename(&fs, "/renamed.txt", "../bad"));
    assert(starstruck_vfs_delete(&fs, "/renamed.txt"));
    assert(starstruck_vfs_delete(&fs, "/f62"));
    assert(starstruck_vfs_delete(&fs, "/f61"));
    assert(starstruck_vfs_create_directory(&fs, "/", "tree"));
    assert(starstruck_vfs_create_directory(&fs, "/tree", "child"));
    assert(starstruck_vfs_create_file(&fs, "/tree/child", "leaf.txt"));
    assert(starstruck_vfs_write_file(&fs, "/tree/child/leaf.txt", "x", 1U));
    assert(starstruck_vfs_delete(&fs, "/tree"));
    assert(!starstruck_vfs_read_file(
        &fs, "/tree/child/leaf.txt", buffer, sizeof(buffer), &length));
    assert(!starstruck_vfs_delete(&fs, "/"));
    assert(!starstruck_vfs_delete(&fs, "/missing"));
    assert(starstruck_vfs_create_file(&fs, "/", "reused-slot"));
    assert(starstruck_vfs_read_file(
        &fs, "/reused-slot", buffer, sizeof(buffer), &length));

    file_facts();
    downloads();
    puts("x86-64 bounded VFS tests passed");
    return 0;
}
