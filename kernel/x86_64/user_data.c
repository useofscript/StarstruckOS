#include "user_data.h"

#define SECTION_FILES 1U
#define SECTION_SETTINGS 2U
#define SECTION_SETUP 3U
#define SECTION_ACCOUNT 4U
#define SECTION_FACTS 5U
#define FACTS_HEADER_SIZE 6U
#define FACTS_ITEM_SIZE 9U
#define SETUP_SECTION_SIZE \
    (1U + STARSTRUCK_USER_DATA_SETUP_SLOTS * STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE)
#define SECTION_HEADER_SIZE 4U
#define ITEM_HEADER_SIZE 6U

static const uint8_t user_data_magic[4] = { 'S', 'S', 'U', 'D' };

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

uint32_t starstruck_user_data_crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFU;
    size_t i;
    uint32_t bit;

    for (i = 0U; i < length; ++i) {
        crc ^= data[i];
        for (bit = 0U; bit < 8U; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

/* The same name rules as vfs.c: 1-31 printable ASCII bytes, no '/', not . or .. */
static int valid_name(const uint8_t *name, size_t length)
{
    size_t i;

    if (length == 0U || length >= STARSTRUCK_VFS_NAME_CAPACITY)
        return 0;
    if ((length == 1U && name[0] == '.') ||
        (length == 2U && name[0] == '.' && name[1] == '.'))
        return 0;
    for (i = 0U; i < length; ++i) {
        if (name[i] < 0x21U || name[i] > 0x7EU || name[i] == '/')
            return 0;
    }
    return 1;
}

int starstruck_user_data_valid_account_text(const char *name, size_t length)
{
    size_t i;

    if (name == 0 && length != 0U)
        return 0;
    for (i = 0U; i < length; ++i) {
        uint8_t byte = (uint8_t)name[i];
        if (byte < 0x20U || byte == 0x7FU)
            return 0;
    }
    return 1;
}

/* The setup-state and account fields of `settings` can be saved. */
static int valid_identity(const struct starstruck_user_settings *settings)
{
    uint32_t slot, i;

    if (settings->setup_slots > 3U ||
        settings->user_name_length > STARSTRUCK_USER_DATA_USER_NAME_MAX ||
        (settings->user_name_length == 0U && settings->display_name_length != 0U) ||
        !starstruck_user_data_valid_account_text(settings->user_name,
            settings->user_name_length) ||
        !starstruck_user_data_valid_account_text(settings->display_name,
            settings->display_name_length))
        return 0;
    /* An empty slot is all zeros, so equal states pack to equal bytes. */
    for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
        if ((settings->setup_slots & (1U << slot)) != 0U)
            continue;
        for (i = 0U; i < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++i) {
            if (settings->setup_record[slot][i] != 0U)
                return 0;
        }
    }
    return 1;
}

static size_t node_name_length(const struct starstruck_vfs_node *node)
{
    size_t length = 0U;

    while (length < STARSTRUCK_VFS_NAME_CAPACITY && node->name[length] != '\0')
        ++length;
    return length;
}

/* Whether an in-memory item can be saved as it is. */
static int savable_node(const struct starstruck_vfs_node *node)
{
    size_t length = node_name_length(node);

    if (!valid_name((const uint8_t *)node->name, length))
        return 0;
    if (node->type == STARSTRUCK_VFS_DIRECTORY)
        return 1;
    return node->type == STARSTRUCK_VFS_FILE &&
        node->size <= STARSTRUCK_VFS_CONTENT_CAPACITY;
}

size_t starstruck_user_data_encode(
    const struct starstruck_vfs *fs,
    const struct starstruck_user_settings *settings,
    uint8_t *out,
    size_t capacity)
{
    /* listed[i]: position (1-based) item i was written at, 0 if not yet. */
    uint8_t listed[STARSTRUCK_VFS_MAX_NODES];
    /* order[n]: the slot of the n-th item listed. */
    uint8_t order[STARSTRUCK_VFS_MAX_NODES];
    uint32_t count = 0U;
    size_t at = STARSTRUCK_USER_DATA_HEADER_SIZE;
    size_t files_at;
    int progress = 1;
    uint16_t i;

    if (fs == 0 || settings == 0 || out == 0 || fs->count == 0U ||
        fs->count > STARSTRUCK_VFS_MAX_NODES || fs->next_id == 0U ||
        settings->privacy_count > STARSTRUCK_USER_DATA_PRIVACY_MAX ||
        !valid_identity(settings))
        return 0U;
    if (capacity > STARSTRUCK_USER_DATA_MAX)
        capacity = STARSTRUCK_USER_DATA_MAX;
    for (i = 0U; i < STARSTRUCK_VFS_MAX_NODES; ++i)
        listed[i] = 0U;

    /* Files: parents before children, so each pass lists every item whose
     * folder is already listed. Items that cannot be saved (and anything
     * inside them) are left out; a valid file system has none. */
    files_at = at;
    if (capacity < at + SECTION_HEADER_SIZE + 2U)
        return 0U;
    at += SECTION_HEADER_SIZE + 2U;
    while (progress) {
        progress = 0;
        for (i = 1U; i < fs->count; ++i) {
            const struct starstruck_vfs_node *node = &fs->nodes[i];
            uint16_t parent = node->parent;
            uint32_t saved_parent;
            size_t name_length, size;

            if (node->used == 0U || listed[i] != 0U || parent >= fs->count ||
                parent == i || !savable_node(node))
                continue;
            if (parent == 0U)
                saved_parent = 0U;
            else if (listed[parent] != 0U &&
                     fs->nodes[parent].type == STARSTRUCK_VFS_DIRECTORY)
                saved_parent = listed[parent];
            else
                continue;
            name_length = node_name_length(node);
            size = node->type == STARSTRUCK_VFS_FILE ? node->size : 0U;
            if (capacity - at < ITEM_HEADER_SIZE + name_length + size)
                return 0U;
            put16(out + at, saved_parent);
            out[at + 2] = node->type;
            out[at + 3] = (uint8_t)name_length;
            put16(out + at + 4, (uint32_t)size);
            at += ITEM_HEADER_SIZE;
            {
                size_t j;
                for (j = 0U; j < name_length; ++j)
                    out[at++] = (uint8_t)node->name[j];
                for (j = 0U; j < size; ++j)
                    out[at++] = (uint8_t)node->content[j];
            }
            order[count] = (uint8_t)i;
            listed[i] = (uint8_t)++count;
            progress = 1;
        }
    }
    out[files_at] = SECTION_FILES;
    out[files_at + 1] = 0U;
    put16(out + files_at + 2, (uint32_t)(at - files_at - SECTION_HEADER_SIZE));
    put16(out + files_at + 4, count);

    /* File facts for WRAITH, in the same order as the files. */
    if (capacity - at < SECTION_HEADER_SIZE + FACTS_HEADER_SIZE + FACTS_ITEM_SIZE * count)
        return 0U;
    out[at] = SECTION_FACTS;
    out[at + 1] = 0U;
    put16(out + at + 2, FACTS_HEADER_SIZE + FACTS_ITEM_SIZE * count);
    at += SECTION_HEADER_SIZE;
    put32(out + at, fs->next_id);
    put16(out + at + 4, count);
    at += FACTS_HEADER_SIZE;
    for (i = 0U; i < count; ++i) {
        const struct starstruck_vfs_node *node = &fs->nodes[order[i]];

        if (node->id == 0U || node->id >= fs->next_id ||
            (node->flags & ~STARSTRUCK_VFS_FLAGS_KNOWN) != 0U ||
            (node->flags != 0U && node->type != STARSTRUCK_VFS_FILE))
            return 0U;
        out[at] = node->flags;
        put32(out + at + 1, node->id);
        put32(out + at + 5, node->type == STARSTRUCK_VFS_FILE ? node->changes : 0U);
        at += FACTS_ITEM_SIZE;
    }

    /* Settings. */
    if (capacity - at < SECTION_HEADER_SIZE + 2U + settings->privacy_count)
        return 0U;
    out[at] = SECTION_SETTINGS;
    out[at + 1] = 0U;
    put16(out + at + 2, 2U + settings->privacy_count);
    at += SECTION_HEADER_SIZE;
    out[at++] = settings->privacy_count;
    for (i = 0U; i < settings->privacy_count; ++i)
        out[at++] = settings->privacy[i] != 0U ? 1U : 0U;
    out[at++] = settings->diagnostic_history_days;

    /* Setup state, once Security and recovery saved a record. */
    if (settings->setup_slots != 0U) {
        uint32_t slot, j;

        if (capacity - at < SECTION_HEADER_SIZE + SETUP_SECTION_SIZE)
            return 0U;
        out[at] = SECTION_SETUP;
        out[at + 1] = 0U;
        put16(out + at + 2, SETUP_SECTION_SIZE);
        at += SECTION_HEADER_SIZE;
        out[at++] = settings->setup_slots;
        for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
            for (j = 0U; j < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++j)
                out[at++] = settings->setup_record[slot][j];
        }
    }

    /* Account name, once one was saved. */
    if (settings->user_name_length != 0U) {
        size_t size = 2U + settings->user_name_length + settings->display_name_length;
        size_t j;

        if (capacity - at < SECTION_HEADER_SIZE + size)
            return 0U;
        out[at] = SECTION_ACCOUNT;
        out[at + 1] = 0U;
        put16(out + at + 2, (uint32_t)size);
        at += SECTION_HEADER_SIZE;
        out[at++] = settings->user_name_length;
        out[at++] = settings->display_name_length;
        for (j = 0U; j < settings->user_name_length; ++j)
            out[at++] = (uint8_t)settings->user_name[j];
        for (j = 0U; j < settings->display_name_length; ++j)
            out[at++] = (uint8_t)settings->display_name[j];
    }

    out[0] = user_data_magic[0];
    out[1] = user_data_magic[1];
    out[2] = user_data_magic[2];
    out[3] = user_data_magic[3];
    put16(out + 4, STARSTRUCK_USER_DATA_VERSION);
    put16(out + 6, 0U);
    put32(out + 8, (uint32_t)(at - STARSTRUCK_USER_DATA_HEADER_SIZE));
    put32(out + 12, starstruck_user_data_crc32(out + STARSTRUCK_USER_DATA_HEADER_SIZE,
        at - STARSTRUCK_USER_DATA_HEADER_SIZE));
    return at;
}

/* What the check pass learned about each saved item. */
struct saved_item {
    const uint8_t *name;
    const uint8_t *content;
    uint16_t parent;
    uint16_t size;
    uint8_t type;
    uint8_t name_length;
};

static int same_name(const struct saved_item *a, const struct saved_item *b)
{
    uint32_t i;

    if (a->name_length != b->name_length)
        return 0;
    for (i = 0U; i < a->name_length; ++i) {
        if (a->name[i] != b->name[i])
            return 0;
    }
    return 1;
}

static int check_files(const uint8_t *data, size_t length,
                       struct saved_item *items, uint32_t *count_out)
{
    uint32_t count, n, j;
    size_t at = 2U;

    if (length < 2U)
        return 0;
    count = get16(data);
    if (count >= STARSTRUCK_VFS_MAX_NODES)
        return 0;
    for (n = 0U; n < count; ++n) {
        struct saved_item *item = &items[n];

        if (length - at < ITEM_HEADER_SIZE)
            return 0;
        item->parent = (uint16_t)get16(data + at);
        item->type = data[at + 2];
        item->name_length = data[at + 3];
        item->size = (uint16_t)get16(data + at + 4);
        at += ITEM_HEADER_SIZE;
        /* The parent is the root or an earlier folder. */
        if (item->parent > n ||
            (item->parent != 0U && items[item->parent - 1U].type != STARSTRUCK_VFS_DIRECTORY))
            return 0;
        if (item->type == STARSTRUCK_VFS_DIRECTORY) {
            if (item->size != 0U)
                return 0;
        } else if (item->type != STARSTRUCK_VFS_FILE ||
                   item->size > STARSTRUCK_VFS_CONTENT_CAPACITY) {
            return 0;
        }
        if (length - at < (size_t)item->name_length + item->size)
            return 0;
        item->name = data + at;
        if (!valid_name(item->name, item->name_length))
            return 0;
        at += item->name_length;
        item->content = data + at;
        at += item->size;
        for (j = 0U; j < n; ++j) {
            if (items[j].parent == item->parent && same_name(&items[j], item))
                return 0;
        }
    }
    if (at != length)
        return 0;
    *count_out = count;
    return 1;
}

static int check_settings(const uint8_t *data, size_t length)
{
    uint32_t count, i;

    if (length < 2U)
        return 0;
    count = data[0];
    if (count > STARSTRUCK_USER_DATA_PRIVACY_MAX || length != 2U + count)
        return 0;
    for (i = 0U; i < count; ++i) {
        if (data[1U + i] > 1U)
            return 0;
    }
    return data[1U + count] != 0U;
}

static int check_setup(const uint8_t *data, size_t length)
{
    uint32_t slot, i;

    if (length != SETUP_SECTION_SIZE || data[0] == 0U || data[0] > 3U)
        return 0;
    for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
        if ((data[0] & (1U << slot)) != 0U)
            continue;
        for (i = 0U; i < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++i) {
            if (data[1U + slot * STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE + i] != 0U)
                return 0;
        }
    }
    return 1;
}

static int check_account(const uint8_t *data, size_t length)
{
    uint32_t user, display;

    if (length < 2U)
        return 0;
    user = data[0];
    display = data[1];
    return user != 0U && user <= STARSTRUCK_USER_DATA_USER_NAME_MAX &&
        length == 2U + user + display &&
        starstruck_user_data_valid_account_text((const char *)data + 2U, user + display);
}

/*
 * The file facts section: u32 next id, u16 count (the number of saved
 * files), then per item, in the files section's order, u8 flags, u32 id,
 * u32 change counter. Ids are not 0, below the next id and all different;
 * only known flags, and only on files; folders have no change count.
 */
static int check_facts(const uint8_t *data, size_t length,
                       const struct saved_item *items, uint32_t item_count)
{
    uint32_t next_id, count, n, j;

    if (length < FACTS_HEADER_SIZE)
        return 0;
    next_id = get32(data);
    count = get16(data + 4);
    if (next_id == 0U || count != item_count ||
        length != FACTS_HEADER_SIZE + (size_t)FACTS_ITEM_SIZE * count)
        return 0;
    for (n = 0U; n < count; ++n) {
        const uint8_t *fact = data + FACTS_HEADER_SIZE + (size_t)FACTS_ITEM_SIZE * n;
        uint32_t id = get32(fact + 1);

        if ((fact[0] & ~STARSTRUCK_VFS_FLAGS_KNOWN) != 0U || id == 0U || id >= next_id)
            return 0;
        if (items[n].type != STARSTRUCK_VFS_FILE && (fact[0] != 0U || get32(fact + 5) != 0U))
            return 0;
        for (j = 0U; j < n; ++j) {
            if (get32(data + FACTS_HEADER_SIZE + (size_t)FACTS_ITEM_SIZE * j + 1U) == id)
                return 0;
        }
    }
    return 1;
}

int starstruck_user_data_decode(
    const uint8_t *data,
    size_t length,
    struct starstruck_vfs *fs,
    struct starstruck_user_settings *settings)
{
    struct saved_item items[STARSTRUCK_VFS_MAX_NODES - 1U];
    const uint8_t *files = 0;
    const uint8_t *saved_settings = 0;
    const uint8_t *saved_setup = 0;
    const uint8_t *saved_account = 0;
    const uint8_t *facts = 0;
    size_t facts_length = 0U;
    uint32_t item_count = 0U;
    size_t body_length, at;
    uint32_t i;

    if (data == 0 || fs == 0 || settings == 0 ||
        length < STARSTRUCK_USER_DATA_HEADER_SIZE || length > STARSTRUCK_USER_DATA_MAX ||
        settings->privacy_count > STARSTRUCK_USER_DATA_PRIVACY_MAX)
        return 0;
    if (data[0] != user_data_magic[0] || data[1] != user_data_magic[1] ||
        data[2] != user_data_magic[2] || data[3] != user_data_magic[3] ||
        get16(data + 4) != STARSTRUCK_USER_DATA_VERSION || get16(data + 6) != 0U)
        return 0;
    body_length = get32(data + 8);
    if (body_length != length - STARSTRUCK_USER_DATA_HEADER_SIZE ||
        get32(data + 12) != starstruck_user_data_crc32(
            data + STARSTRUCK_USER_DATA_HEADER_SIZE, body_length))
        return 0;

    /* Check every section before changing anything. */
    at = STARSTRUCK_USER_DATA_HEADER_SIZE;
    while (at < length) {
        uint32_t tag, section_length;

        if (length - at < SECTION_HEADER_SIZE || data[at + 1] != 0U)
            return 0;
        tag = data[at];
        section_length = get16(data + at + 2);
        at += SECTION_HEADER_SIZE;
        if (length - at < section_length)
            return 0;
        if (tag == SECTION_FILES) {
            if (files != 0 || !check_files(data + at, section_length, items, &item_count))
                return 0;
            files = data + at;
        } else if (tag == SECTION_SETTINGS) {
            if (saved_settings != 0 || !check_settings(data + at, section_length))
                return 0;
            saved_settings = data + at;
        } else if (tag == SECTION_SETUP) {
            if (saved_setup != 0 || !check_setup(data + at, section_length))
                return 0;
            saved_setup = data + at;
        } else if (tag == SECTION_ACCOUNT) {
            if (saved_account != 0 || !check_account(data + at, section_length))
                return 0;
            saved_account = data + at;
        } else if (tag == SECTION_FACTS) {
            if (facts != 0)
                return 0;
            facts = data + at;
            facts_length = section_length;
        }
        at += section_length;
    }
    /* Facts belong to the files, so they are checked once both are known. A
     * save with files and no facts is from before facts existed. */
    if (facts != 0 && (files == 0 || !check_facts(facts, facts_length, items, item_count)))
        return 0;

    if (files != 0) {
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
        fs->nodes[0].type = STARSTRUCK_VFS_DIRECTORY;
        fs->nodes[0].used = 1U;
        /* Item n is stored in slot n + 1, so saved parent numbers are slots. */
        for (i = 0U; i < item_count; ++i) {
            struct starstruck_vfs_node *node = &fs->nodes[i + 1U];
            uint32_t j;

            for (j = 0U; j < items[i].name_length; ++j)
                node->name[j] = (char)items[i].name[j];
            node->name[items[i].name_length] = '\0';
            for (j = 0U; j < items[i].size; ++j)
                node->content[j] = (char)items[i].content[j];
            if (items[i].size < STARSTRUCK_VFS_CONTENT_CAPACITY)
                node->content[items[i].size] = '\0';
            node->parent = items[i].parent;
            node->size = items[i].size;
            node->type = items[i].type;
            node->used = 1U;
            if (facts != 0) {
                const uint8_t *fact = facts + FACTS_HEADER_SIZE + (size_t)FACTS_ITEM_SIZE * i;
                node->flags = fact[0];
                node->id = get32(fact + 1);
                node->changes = get32(fact + 5);
            } else {
                /* A save from before file facts: new ids, nothing marked. */
                node->id = i + 1U;
            }
        }
        fs->next_id = facts != 0 ? get32(facts) : item_count + 1U;
        /* Notices name ids of the files that were there before. */
        fs->downloads.count = 0U;
        fs->downloads.dropped = 0U;
        fs->count = (uint16_t)(item_count + 1U);
        ++fs->generation;
    }
    if (saved_settings != 0) {
        uint32_t count = saved_settings[0];

        for (i = 0U; i < count && i < settings->privacy_count; ++i)
            settings->privacy[i] = saved_settings[1U + i];
        settings->diagnostic_history_days = saved_settings[1U + count];
    }
    if (saved_setup != 0) {
        uint32_t slot, j;

        settings->setup_slots = saved_setup[0];
        for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
            for (j = 0U; j < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++j)
                settings->setup_record[slot][j] =
                    saved_setup[1U + slot * STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE + j];
        }
    }
    if (saved_account != 0) {
        uint32_t j;

        settings->user_name_length = saved_account[0];
        settings->display_name_length = saved_account[1];
        for (j = 0U; j < settings->user_name_length; ++j)
            settings->user_name[j] = (char)saved_account[2U + j];
        for (j = 0U; j < settings->display_name_length; ++j)
            settings->display_name[j] = (char)saved_account[2U + settings->user_name_length + j];
    }
    return 1;
}
