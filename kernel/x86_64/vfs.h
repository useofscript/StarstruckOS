#ifndef STARSTRUCK_X86_64_VFS_H
#define STARSTRUCK_X86_64_VFS_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_VFS_MAX_NODES 64U
#define STARSTRUCK_VFS_NAME_CAPACITY 32U
#define STARSTRUCK_VFS_CONTENT_CAPACITY 256U
#define STARSTRUCK_VFS_PATH_CAPACITY 128U

enum starstruck_vfs_node_type {
    STARSTRUCK_VFS_DIRECTORY = 1,
    STARSTRUCK_VFS_FILE = 2
};

/*
 * File facts for Fyxa WRAITH (docs/security/WRAITH.md section 10,
 * docs/architecture/storage.md "File facts for WRAITH"):
 *
 *  - The "from outside" mark (flags bit 0): the file was downloaded or
 *    copied in from removable media or another machine. Only the store
 *    sets it (starstruck_vfs_mark_from_outside); no call clears it.
 *    Writing, renaming and copying a file keep it.
 *  - The file id: a number given to every item when it is made and never
 *    given again, not even after the item is deleted.
 *  - The change counter: goes up by one every time a file's contents are
 *    written, so WRAITH can cache a verdict by (id, changes) and hash a
 *    file once, not at every start.
 *
 * All three are saved with Files and come back after a restart.
 */
#define STARSTRUCK_VFS_FLAG_FROM_OUTSIDE 0x01U
/* Every flag the store knows; a save with any other bit is refused. */
#define STARSTRUCK_VFS_FLAGS_KNOWN 0x01U

struct starstruck_vfs_node {
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    char content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    uint16_t parent;
    uint16_t size;
    uint8_t type;
    uint8_t used;
    uint8_t flags;
    uint32_t id;
    uint32_t changes;
};

/*
 * The Downloads folder. Files made in it are marked "from outside" by the
 * store, and each new or changed file there leaves a notice for Fyxa WRAITH
 * (a small queue, not saved: after a restart WRAITH's quick scan covers
 * the folder). Read notices with starstruck_vfs_downloads_next.
 */
#define STARSTRUCK_VFS_DOWNLOADS_PARENT "/home"
#define STARSTRUCK_VFS_DOWNLOADS_NAME "Downloads"
#define STARSTRUCK_VFS_DOWNLOADS_PATH "/home/Downloads"
#define STARSTRUCK_VFS_NOTICE_SLOTS 8U

struct starstruck_vfs_notices {
    /* Ids of files with news, oldest first; each id at most once. */
    uint32_t id[STARSTRUCK_VFS_NOTICE_SLOTS];
    uint8_t count;
    /* Notices that did not fit since the last one was read. */
    uint8_t dropped;
};

/* One "new file arrived" notice. */
struct starstruck_vfs_notice {
    uint32_t id;
    uint32_t changes;
    /* Notices lost since the last one read (the queue was full): WRAITH
     * should scan the whole folder. */
    uint32_t dropped;
    uint16_t size;
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
};

struct starstruck_vfs {
    struct starstruck_vfs_node nodes[STARSTRUCK_VFS_MAX_NODES];
    uint16_t count;
    /* Goes up by one with every change, so a saver can tell when to save. */
    uint32_t generation;
    /* The id the next new item gets. Never 0; ids are never reused. */
    uint32_t next_id;
    struct starstruck_vfs_notices downloads;
};

/* What starstruck_vfs_facts reports about one item. */
struct starstruck_vfs_facts {
    uint32_t id;
    uint32_t changes;
    uint8_t type;
    uint8_t from_outside;
};

struct starstruck_vfs_entry {
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    uint16_t size;
    uint8_t type;
};

int starstruck_vfs_init(struct starstruck_vfs *fs);
int starstruck_vfs_create_directory(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name);
int starstruck_vfs_create_file(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name);
int starstruck_vfs_rename(
    struct starstruck_vfs *fs,
    const char *path,
    const char *new_name);
int starstruck_vfs_delete(
    struct starstruck_vfs *fs,
    const char *path);
int starstruck_vfs_write_file(
    struct starstruck_vfs *fs,
    const char *path,
    const char *content,
    size_t length);
int starstruck_vfs_read_file(
    const struct starstruck_vfs *fs,
    const char *path,
    char *buffer,
    size_t capacity,
    size_t *length_out);
/*
 * Copy the file at `path` into the folder `parent_path` as `name`. The copy
 * gets its own id and keeps the "from outside" mark.
 */
int starstruck_vfs_copy_file(
    struct starstruck_vfs *fs,
    const char *path,
    const char *parent_path,
    const char *name);
/* Report the id, change counter, type and "from outside" mark of an item. */
int starstruck_vfs_facts(
    const struct starstruck_vfs *fs,
    const char *path,
    struct starstruck_vfs_facts *facts);
/*
 * Mark the file at `path` as from outside. For the code that brings files
 * in (downloads, copies from removable media); there is no call to undo it.
 */
int starstruck_vfs_mark_from_outside(
    struct starstruck_vfs *fs,
    const char *path);
/*
 * Take the oldest "new file arrived" notice for the Downloads folder. A file
 * made there, or written while it is there, leaves one; several changes to
 * one file before it is read leave one notice with the latest counter. A
 * file deleted or renamed away before its notice is read leaves none.
 * Returns 1 and fills `notice` (name and size as they are now), or 0 when
 * there is nothing new. For Fyxa WRAITH only (kernel.c hands it on through
 * starstruck_wraith_downloads_next).
 */
int starstruck_vfs_downloads_next(
    struct starstruck_vfs *fs,
    struct starstruck_vfs_notice *notice);
/* The slot of the item at `path`, or -1. For the store's own code (kernel.c). */
int starstruck_vfs_slot(const struct starstruck_vfs *fs, const char *path);
/* Make the Downloads folder if it is missing (after loading an old save). */
int starstruck_vfs_ensure_downloads(struct starstruck_vfs *fs);
int starstruck_vfs_list_directory(
    const struct starstruck_vfs *fs,
    const char *path,
    struct starstruck_vfs_entry *entries,
    size_t capacity,
    size_t *count_out);

#endif
