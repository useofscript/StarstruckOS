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

int main(void)
{
    struct starstruck_vfs fs;
    struct starstruck_vfs_entry entries[8];
    char buffer[STARSTRUCK_VFS_CONTENT_CAPACITY + 1U];
    size_t count, length;

    assert(starstruck_vfs_init(&fs));
    assert(fs.count == 6U);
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
    assert(count == 1U && entries[0].type == STARSTRUCK_VFS_DIRECTORY);
    assert(starstruck_vfs_list_directory(
        &fs, "/home/documents", entries, 8U, &count));
    assert(count == 1U && entries[0].type == STARSTRUCK_VFS_FILE);
    assert(starstruck_vfs_list_directory(
        &fs, "//home///", entries, 8U, &count));
    assert(count == 1U);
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
    assert(count == STARSTRUCK_VFS_MAX_NODES - 4U);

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
    puts("x86-64 bounded VFS tests passed");
    return 0;
}
