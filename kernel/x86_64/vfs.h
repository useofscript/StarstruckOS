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

struct starstruck_vfs_node {
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    char content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    uint16_t parent;
    uint16_t size;
    uint8_t type;
    uint8_t used;
};

struct starstruck_vfs {
    struct starstruck_vfs_node nodes[STARSTRUCK_VFS_MAX_NODES];
    uint16_t count;
    /* Goes up by one with every change, so a saver can tell when to save. */
    uint32_t generation;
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
int starstruck_vfs_list_directory(
    const struct starstruck_vfs *fs,
    const char *path,
    struct starstruck_vfs_entry *entries,
    size_t capacity,
    size_t *count_out);

#endif
