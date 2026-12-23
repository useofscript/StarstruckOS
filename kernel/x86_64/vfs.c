#include "vfs.h"

static size_t bounded_length(const char *text, size_t limit)
{
    size_t length = 0U;
    if (text == 0)
        return limit;
    while (length < limit && text[length] != '\0')
        ++length;
    return length;
}

static int valid_name(const char *name, size_t *length_out)
{
    size_t length, i;
    if (name == 0 || length_out == 0)
        return 0;
    length = bounded_length(name, STARSTRUCK_VFS_NAME_CAPACITY);
    if (length == 0U || length >= STARSTRUCK_VFS_NAME_CAPACITY)
        return 0;
    if ((length == 1U && name[0] == '.') ||
        (length == 2U && name[0] == '.' && name[1] == '.'))
        return 0;
    for (i = 0U; i < length; ++i) {
        unsigned char value = (unsigned char)name[i];
        if (value < 0x21U || value > 0x7EU || value == '/')
            return 0;
    }
    *length_out = length;
    return 1;
}

static int find_child(
    const struct starstruck_vfs *fs,
    uint16_t parent,
    const char *name,
    size_t name_length)
{
    uint16_t i;
    for (i = 1U; i < fs->count; ++i) {
        const struct starstruck_vfs_node *node = &fs->nodes[i];
        size_t existing_length;
        if (node->used == 0U || node->parent != parent)
            continue;
        existing_length = bounded_length(node->name,
            STARSTRUCK_VFS_NAME_CAPACITY);
        if (existing_length == name_length) {
            size_t j;
            for (j = 0U; j < name_length; ++j) {
                if (node->name[j] != name[j])
                    break;
            }
            if (j == name_length)
                return (int)i;
        }
    }
    return -1;
}

static int resolve_path(
    const struct starstruck_vfs *fs,
    const char *path)
{
    size_t path_length, offset = 1U;
    uint16_t current = 0U;

    if (fs == 0 || fs->count == 0U ||
        fs->count > STARSTRUCK_VFS_MAX_NODES ||
        path == 0 || path[0] != '/')
        return -1;
    path_length = bounded_length(path, STARSTRUCK_VFS_PATH_CAPACITY);
    if (path_length == 0U || path_length >= STARSTRUCK_VFS_PATH_CAPACITY)
        return -1;

    while (offset < path_length) {
        char component[STARSTRUCK_VFS_NAME_CAPACITY];
        size_t length = 0U;
        int child;

        if (fs->nodes[current].type != STARSTRUCK_VFS_DIRECTORY)
            return -1;
        while (offset < path_length && path[offset] == '/')
            ++offset;
        if (offset >= path_length)
            break;
        while (offset < path_length && path[offset] != '/') {
            if (length >= STARSTRUCK_VFS_NAME_CAPACITY - 1U)
                return -1;
            component[length++] = path[offset++];
        }
        component[length] = '\0';

        if (length == 1U && component[0] == '.')
            continue;
        if (length == 2U && component[0] == '.' && component[1] == '.') {
            current = fs->nodes[current].parent;
            continue;
        }
        child = find_child(fs, current, component, length);
        if (child < 0)
            return -1;
        current = (uint16_t)child;
    }
    if (path_length > 1U && path[path_length - 1U] == '/' &&
        fs->nodes[current].type != STARSTRUCK_VFS_DIRECTORY)
        return -1;
    return (int)current;
}

/* The Downloads folder's slot, or -1 if there is none. */
static int downloads_slot(const struct starstruck_vfs *fs)
{
    int slot = resolve_path(fs, STARSTRUCK_VFS_DOWNLOADS_PATH);

    if (slot <= 0 || fs->nodes[slot].type != STARSTRUCK_VFS_DIRECTORY)
        return -1;
    return slot;
}

/* Note news about the file in `slot`, if it sits in Downloads. */
static void notice_download(struct starstruck_vfs *fs, uint16_t slot)
{
    struct starstruck_vfs_notices *queue = &fs->downloads;
    int folder = downloads_slot(fs);
    uint32_t id = fs->nodes[slot].id, i;

    if (folder < 0 || fs->nodes[slot].parent != (uint16_t)folder ||
        fs->nodes[slot].type != STARSTRUCK_VFS_FILE || id == 0U)
        return;
    for (i = 0U; i < queue->count; ++i) {
        if (queue->id[i] == id)
            return;
    }
    if (queue->count >= STARSTRUCK_VFS_NOTICE_SLOTS) {
        if (queue->dropped < 0xFFU)
            ++queue->dropped;
        return;
    }
    queue->id[queue->count++] = id;
}

static void delete_node_tree(struct starstruck_vfs *fs, uint16_t index)
{
    uint16_t i;
    for (i = 1U; i < fs->count; ++i) {
        if (fs->nodes[i].used != 0U && fs->nodes[i].parent == index)
            delete_node_tree(fs, i);
    }
    fs->nodes[index].used = 0U;
    fs->nodes[index].name[0] = '\0';
    fs->nodes[index].content[0] = '\0';
    fs->nodes[index].size = 0U;
    fs->nodes[index].type = 0U;
    fs->nodes[index].parent = 0U;
    fs->nodes[index].flags = 0U;
    fs->nodes[index].id = 0U;
    fs->nodes[index].changes = 0U;
}

/* Make an item; returns its slot, or -1. */
static int create_node_slot(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name,
    uint8_t type)
{
    int parent;
    size_t name_length;
    struct starstruck_vfs_node *node;
    uint16_t slot;

    if (fs == 0 || fs->count == 0U ||
        fs->count > STARSTRUCK_VFS_MAX_NODES ||
        !valid_name(name, &name_length) ||
        (type != STARSTRUCK_VFS_DIRECTORY && type != STARSTRUCK_VFS_FILE) ||
        fs->next_id == 0U || fs->next_id == UINT32_MAX)
        return -1;
    parent = resolve_path(fs, parent_path);
    if (parent < 0 ||
        fs->nodes[parent].type != STARSTRUCK_VFS_DIRECTORY ||
        find_child(fs, (uint16_t)parent, name, name_length) >= 0)
        return -1;

    for (slot = 1U; slot < fs->count; ++slot)
        if (fs->nodes[slot].used == 0U)
            break;
    if (slot == fs->count && fs->count >= STARSTRUCK_VFS_MAX_NODES)
        return -1;
    node = &fs->nodes[slot];
    node->name[0] = '\0';
    node->content[0] = '\0';
    node->parent = (uint16_t)parent;
    node->size = 0U;
    node->type = type;
    node->used = 1U;
    node->flags = 0U;
    node->id = fs->next_id++;
    node->changes = 0U;
    {
        size_t i;
        for (i = 0U; i < name_length; ++i)
            node->name[i] = name[i];
        node->name[name_length] = '\0';
    }
    if (slot == fs->count)
        ++fs->count;
    /* A file made in Downloads came from outside. */
    if (type == STARSTRUCK_VFS_FILE && parent == downloads_slot(fs)) {
        node->flags |= STARSTRUCK_VFS_FLAG_FROM_OUTSIDE;
        notice_download(fs, slot);
    }
    ++fs->generation;
    return (int)slot;
}

static int create_node(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name,
    uint8_t type)
{
    return create_node_slot(fs, parent_path, name, type) > 0;
}

int starstruck_vfs_init(struct starstruck_vfs *fs)
{
    uint16_t i;
    if (fs == 0)
        return 0;
    for (i = 0U; i < STARSTRUCK_VFS_MAX_NODES; ++i) {
        fs->nodes[i].name[0] = '\0';
        fs->nodes[i].content[0] = '\0';
        fs->nodes[i].parent = 0U;
        fs->nodes[i].size = 0U;
        fs->nodes[i].type = 0U;
        fs->nodes[i].used = 0U;
        fs->nodes[i].flags = 0U;
        fs->nodes[i].id = 0U;
        fs->nodes[i].changes = 0U;
    }
    fs->count = 1U;
    fs->next_id = 1U;
    fs->downloads.count = 0U;
    fs->downloads.dropped = 0U;
    fs->nodes[0].type = STARSTRUCK_VFS_DIRECTORY;
    fs->nodes[0].used = 1U;

    if (!starstruck_vfs_create_directory(fs, "/", "home") ||
        !starstruck_vfs_create_directory(fs, STARSTRUCK_VFS_DOWNLOADS_PARENT,
            STARSTRUCK_VFS_DOWNLOADS_NAME) ||
        !starstruck_vfs_create_directory(fs, "/", "system") ||
        !starstruck_vfs_create_directory(fs, "/", "apps") ||
        !starstruck_vfs_create_file(fs, "/", "welcome.txt") ||
        !starstruck_vfs_create_file(fs, "/system", "readme.txt"))
        return 0;

    if (!starstruck_vfs_write_file(
            fs, "/welcome.txt", "WELCOME TO STARSTRUCKOS", 23U) ||
        !starstruck_vfs_write_file(
            fs, "/system/readme.txt", "VOLATILE MEMORY FILESYSTEM", 26U))
        return 0;
    /* The starting files are not a change anyone needs to save. */
    fs->generation = 0U;
    return 1;
}

int starstruck_vfs_create_directory(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name)
{
    return create_node(fs, parent_path, name, STARSTRUCK_VFS_DIRECTORY);
}

int starstruck_vfs_create_file(
    struct starstruck_vfs *fs,
    const char *parent_path,
    const char *name)
{
    return create_node(fs, parent_path, name, STARSTRUCK_VFS_FILE);
}

int starstruck_vfs_rename(
    struct starstruck_vfs *fs,
    const char *path,
    const char *new_name)
{
    int index;
    int duplicate;
    size_t name_length;
    if (fs == 0 || !valid_name(new_name, &name_length))
        return 0;
    index = resolve_path(fs, path);
    if (index <= 0 || fs->nodes[index].used == 0U)
        return 0;
    duplicate = find_child(fs, fs->nodes[index].parent,
        new_name, name_length);
    if (duplicate >= 0 && duplicate != index)
        return 0;
    {
        size_t i;
        for (i = 0U; i < name_length; ++i)
            fs->nodes[index].name[i] = new_name[i];
        fs->nodes[index].name[name_length] = '\0';
    }
    ++fs->generation;
    return 1;
}

int starstruck_vfs_delete(
    struct starstruck_vfs *fs,
    const char *path)
{
    int index;
    if (fs == 0)
        return 0;
    index = resolve_path(fs, path);
    if (index <= 0 || fs->nodes[index].used == 0U)
        return 0;
    delete_node_tree(fs, (uint16_t)index);
    ++fs->generation;
    return 1;
}

int starstruck_vfs_write_file(
    struct starstruck_vfs *fs,
    const char *path,
    const char *content,
    size_t length)
{
    int index;
    size_t i;
    struct starstruck_vfs_node *node;

    if (fs == 0 || length > STARSTRUCK_VFS_CONTENT_CAPACITY ||
        (content == 0 && length != 0U))
        return 0;
    index = resolve_path(fs, path);
    if (index < 0)
        return 0;
    node = &fs->nodes[index];
    if (node->type != STARSTRUCK_VFS_FILE)
        return 0;
    for (i = 0U; i < length; ++i)
        node->content[i] = content[i];
    if (length < STARSTRUCK_VFS_CONTENT_CAPACITY)
        node->content[length] = '\0';
    node->size = (uint16_t)length;
    /* Wraps only after 4 billion writes to one file. */
    ++node->changes;
    notice_download(fs, (uint16_t)index);
    ++fs->generation;
    return 1;
}

int starstruck_vfs_copy_file(
    struct starstruck_vfs *fs,
    const char *path,
    const char *parent_path,
    const char *name)
{
    int source, copy;
    size_t i;

    if (fs == 0)
        return 0;
    source = resolve_path(fs, path);
    if (source <= 0 || fs->nodes[source].type != STARSTRUCK_VFS_FILE)
        return 0;
    copy = create_node_slot(fs, parent_path, name, STARSTRUCK_VFS_FILE);
    if (copy <= 0)
        return 0;
    for (i = 0U; i < STARSTRUCK_VFS_CONTENT_CAPACITY; ++i)
        fs->nodes[copy].content[i] = fs->nodes[source].content[i];
    fs->nodes[copy].size = fs->nodes[source].size;
    /* A copy made on this machine is still from outside. */
    fs->nodes[copy].flags |= fs->nodes[source].flags;
    return 1;
}

int starstruck_vfs_facts(
    const struct starstruck_vfs *fs,
    const char *path,
    struct starstruck_vfs_facts *facts)
{
    int index;

    if (facts == 0)
        return 0;
    index = resolve_path(fs, path);
    if (index < 0)
        return 0;
    facts->id = fs->nodes[index].id;
    facts->changes = fs->nodes[index].changes;
    facts->type = fs->nodes[index].type;
    facts->from_outside =
        (fs->nodes[index].flags & STARSTRUCK_VFS_FLAG_FROM_OUTSIDE) != 0U ? 1U : 0U;
    return 1;
}

int starstruck_vfs_mark_from_outside(
    struct starstruck_vfs *fs,
    const char *path)
{
    int index;

    if (fs == 0)
        return 0;
    index = resolve_path(fs, path);
    if (index <= 0 || fs->nodes[index].type != STARSTRUCK_VFS_FILE)
        return 0;
    if ((fs->nodes[index].flags & STARSTRUCK_VFS_FLAG_FROM_OUTSIDE) == 0U) {
        fs->nodes[index].flags |= STARSTRUCK_VFS_FLAG_FROM_OUTSIDE;
        ++fs->generation;
    }
    return 1;
}

int starstruck_vfs_read_file(
    const struct starstruck_vfs *fs,
    const char *path,
    char *buffer,
    size_t capacity,
    size_t *length_out)
{
    int index;
    size_t i;
    const struct starstruck_vfs_node *node;

    if (length_out == 0)
        return 0;
    index = resolve_path(fs, path);
    if (index < 0)
        return 0;
    node = &fs->nodes[index];
    if (node->type != STARSTRUCK_VFS_FILE)
        return 0;
    *length_out = node->size;
    if (capacity < node->size || (buffer == 0 && node->size != 0U))
        return 0;
    for (i = 0U; i < node->size; ++i)
        buffer[i] = node->content[i];
    if (node->size < capacity)
        buffer[node->size] = '\0';
    return 1;
}

int starstruck_vfs_list_directory(
    const struct starstruck_vfs *fs,
    const char *path,
    struct starstruck_vfs_entry *entries,
    size_t capacity,
    size_t *count_out)
{
    int index;
    size_t count = 0U;
    uint16_t i;

    if (count_out == 0)
        return 0;
    index = resolve_path(fs, path);
    if (index < 0 || fs->nodes[index].type != STARSTRUCK_VFS_DIRECTORY)
        return 0;

    for (i = 1U; i < fs->count; ++i) {
        const struct starstruck_vfs_node *node = &fs->nodes[i];
        if (node->used != 0U && node->parent == (uint16_t)index)
            ++count;
    }
    *count_out = count;
    if (count > capacity || (entries == 0 && count != 0U))
        return 0;

    count = 0U;
    for (i = 1U; i < fs->count; ++i) {
        const struct starstruck_vfs_node *node = &fs->nodes[i];
        size_t j;
        if (node->used == 0U || node->parent != (uint16_t)index)
            continue;
        for (j = 0U; j < STARSTRUCK_VFS_NAME_CAPACITY; ++j)
            entries[count].name[j] = node->name[j];
        entries[count].size = node->size;
        entries[count].type = node->type;
        ++count;
    }
    *count_out = count;
    return 1;
}

int starstruck_vfs_downloads_next(
    struct starstruck_vfs *fs,
    struct starstruck_vfs_notice *notice)
{
    struct starstruck_vfs_notices *queue;

    if (fs == 0 || notice == 0)
        return 0;
    queue = &fs->downloads;
    while (queue->count != 0U) {
        uint32_t id = queue->id[0], i;
        int folder = downloads_slot(fs);
        uint16_t slot;

        for (i = 1U; i < queue->count; ++i)
            queue->id[i - 1U] = queue->id[i];
        --queue->count;
        /* Report the file as it is now; skip one that left the folder. */
        for (slot = 1U; slot < fs->count; ++slot) {
            const struct starstruck_vfs_node *node = &fs->nodes[slot];

            if (node->used == 0U || node->id != id)
                continue;
            if (folder < 0 || node->parent != (uint16_t)folder ||
                node->type != STARSTRUCK_VFS_FILE)
                break;
            notice->id = id;
            notice->changes = node->changes;
            notice->size = node->size;
            notice->dropped = queue->dropped;
            queue->dropped = 0U;
            for (i = 0U; i < STARSTRUCK_VFS_NAME_CAPACITY; ++i)
                notice->name[i] = node->name[i];
            return 1;
        }
    }
    /* Nothing left, but some news was lost: report that alone. */
    if (queue->dropped != 0U) {
        notice->id = 0U;
        notice->changes = 0U;
        notice->size = 0U;
        notice->dropped = queue->dropped;
        notice->name[0] = '\0';
        queue->dropped = 0U;
        return 1;
    }
    return 0;
}

int starstruck_vfs_ensure_downloads(struct starstruck_vfs *fs)
{
    if (fs == 0)
        return 0;
    if (downloads_slot(fs) > 0)
        return 1;
    return starstruck_vfs_create_directory(fs, STARSTRUCK_VFS_DOWNLOADS_PARENT,
        STARSTRUCK_VFS_DOWNLOADS_NAME);
}

int starstruck_vfs_slot(const struct starstruck_vfs *fs, const char *path)
{
    return resolve_path(fs, path);
}
