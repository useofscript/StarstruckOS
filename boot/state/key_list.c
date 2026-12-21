#include "key_list.h"

#include "monocypher-ed25519.h"

#define CLOCK_SKEW_SECONDS UINT64_C(86400)

static void clear_bytes(void *data, size_t size)
{
    volatile uint8_t *p = (volatile uint8_t *)data;
    size_t i;

    for (i = 0; i < size; ++i)
        p[i] = 0u;
}

static void copy_bytes(void *to, const void *from, size_t size)
{
    uint8_t *t = (uint8_t *)to;
    const uint8_t *f = (const uint8_t *)from;
    size_t i;

    for (i = 0; i < size; ++i)
        t[i] = f[i];
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

static int all_zero(const uint8_t *p, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i)
        if (p[i] != 0u)
            return 0;
    return 1;
}

/*
 * Layout (little-endian):
 *   header 64: 0 magic, 4 version u16, 6 header_size u16, 8 total_size u32,
 *   12 key_count u16, 14 entry_size u16, 16 sequence u64, 24 issued_at u64,
 *   32 expires_at u64, 40 root_key_id [8], 48 reserved [16].
 *   entry 64: 0 public_key [32], 32 not_before u64, 40 not_after u64,
 *   48 usage u32, 52 reserved [12].
 *   then the root's Ed25519 signature over everything before it.
 */
enum starstruck_key_list_result starstruck_key_list_parse(
    const void *data, size_t size, struct starstruck_key_list *out)
{
    const uint8_t *in = (const uint8_t *)data;
    struct starstruck_key_list list;
    uint32_t count;
    size_t expected;
    uint32_t i;
    uint32_t j;

    if (out == NULL)
        return STARSTRUCK_KEY_LIST_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (data == NULL)
        return STARSTRUCK_KEY_LIST_ERR_ARGUMENT;
    if (size < STARSTRUCK_KEY_LIST_HEADER_SIZE + STARSTRUCK_KEY_LIST_SIGNATURE_SIZE ||
        size > STARSTRUCK_KEY_LIST_MAX_SIZE)
        return STARSTRUCK_KEY_LIST_ERR_SIZE;
    if (get32(in) != STARSTRUCK_KEY_LIST_MAGIC)
        return STARSTRUCK_KEY_LIST_ERR_MAGIC;
    if (get16(in + 4) != STARSTRUCK_KEY_LIST_VERSION)
        return STARSTRUCK_KEY_LIST_ERR_VERSION;
    if (get16(in + 6) != STARSTRUCK_KEY_LIST_HEADER_SIZE ||
        get16(in + 14) != STARSTRUCK_KEY_LIST_ENTRY_SIZE)
        return STARSTRUCK_KEY_LIST_ERR_LAYOUT;
    if (!all_zero(in + 48, 16))
        return STARSTRUCK_KEY_LIST_ERR_RESERVED;
    count = get16(in + 12);
    if (count < 1u || count > STARSTRUCK_KEY_LIST_MAX_KEYS)
        return STARSTRUCK_KEY_LIST_ERR_KEY_COUNT;
    expected = STARSTRUCK_KEY_LIST_HEADER_SIZE +
               (size_t)count * STARSTRUCK_KEY_LIST_ENTRY_SIZE +
               STARSTRUCK_KEY_LIST_SIGNATURE_SIZE;
    if (get32(in + 8) != expected || size != expected)
        return STARSTRUCK_KEY_LIST_ERR_SIZE;

    clear_bytes(&list, sizeof(list));
    list.sequence = get64(in + 16);
    list.issued_at = get64(in + 24);
    list.expires_at = get64(in + 32);
    copy_bytes(list.root_key_id, in + 40, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    list.key_count = count;
    if (list.sequence == 0u)
        return STARSTRUCK_KEY_LIST_ERR_SEQUENCE_ZERO;
    if (list.expires_at <= list.issued_at)
        return STARSTRUCK_KEY_LIST_ERR_TIMES;

    for (i = 0; i < count; ++i) {
        const uint8_t *p = in + STARSTRUCK_KEY_LIST_HEADER_SIZE +
                           (size_t)i * STARSTRUCK_KEY_LIST_ENTRY_SIZE;
        struct starstruck_key_list_entry *e = &list.keys[i];

        if (!all_zero(p + 52, 12))
            return STARSTRUCK_KEY_LIST_ERR_RESERVED;
        copy_bytes(e->public_key, p, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
        e->not_before = get64(p + 32);
        e->not_after = get64(p + 40);
        e->usage = get32(p + 48);
        if (e->usage == 0u || (e->usage & ~STARSTRUCK_KEY_USE_KNOWN) != 0u)
            return STARSTRUCK_KEY_LIST_ERR_USAGE;
        if (e->not_after <= e->not_before)
            return STARSTRUCK_KEY_LIST_ERR_WINDOW;
        starstruck_boot_key_id(e->public_key, e->key_id);
        if (bytes_equal(e->key_id, list.root_key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE))
            return STARSTRUCK_KEY_LIST_ERR_ROOT_LISTED;
        for (j = 0; j < i; ++j)
            if (bytes_equal(list.keys[j].public_key, e->public_key,
                            STARSTRUCK_BOOT_PUBLIC_KEY_SIZE) ||
                bytes_equal(list.keys[j].key_id, e->key_id,
                            STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE))
                return STARSTRUCK_KEY_LIST_ERR_DUPLICATE;
    }

    list.signed_size = size - STARSTRUCK_KEY_LIST_SIGNATURE_SIZE;
    copy_bytes(list.signature, in + list.signed_size, STARSTRUCK_KEY_LIST_SIGNATURE_SIZE);
    copy_bytes(out, &list, sizeof(list));
    return STARSTRUCK_KEY_LIST_OK;
}

enum starstruck_key_list_result starstruck_key_list_verify(
    const void *data, size_t size,
    const struct starstruck_key_list_policy *policy,
    struct starstruck_key_list *out)
{
    struct starstruck_key_list list;
    const struct starstruck_boot_key *root;
    enum starstruck_key_list_result result;

    if (out == NULL)
        return STARSTRUCK_KEY_LIST_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (policy == NULL || (policy->roots == NULL && policy->root_count != 0u))
        return STARSTRUCK_KEY_LIST_ERR_ARGUMENT;

    result = starstruck_key_list_parse(data, size, &list);
    if (result != STARSTRUCK_KEY_LIST_OK)
        return result;
    root = starstruck_boot_find_key(policy->roots, policy->root_count, list.root_key_id);
    if (root == NULL)
        return STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT;
    if (crypto_ed25519_check(list.signature, root->public_key,
                             (const uint8_t *)data, list.signed_size) != 0)
        return STARSTRUCK_KEY_LIST_ERR_SIGNATURE;
    if (list.sequence < policy->minimum_sequence)
        return STARSTRUCK_KEY_LIST_ERR_OLDER;
    if (policy->check_time) {
        if (policy->now == 0u)
            return STARSTRUCK_KEY_LIST_ERR_CLOCK_UNKNOWN;
        if (policy->now >= list.expires_at)
            return STARSTRUCK_KEY_LIST_ERR_EXPIRED;
        if (list.issued_at > policy->now &&
            list.issued_at - policy->now > CLOCK_SKEW_SECONDS)
            return STARSTRUCK_KEY_LIST_ERR_NOT_YET_VALID;
    }
    copy_bytes(out, &list, sizeof(list));
    return STARSTRUCK_KEY_LIST_OK;
}

size_t starstruck_key_list_keys_for(
    const struct starstruck_key_list *list, uint32_t usage,
    int check_time, uint64_t now,
    struct starstruck_boot_key *out, size_t capacity)
{
    size_t written = 0;
    uint32_t i;

    if (list == NULL || out == NULL || usage == 0u ||
        (usage & ~STARSTRUCK_KEY_USE_KNOWN) != 0u || (usage & (usage - 1u)) != 0u)
        return 0;
    for (i = 0; i < list->key_count && i < STARSTRUCK_KEY_LIST_MAX_KEYS; ++i) {
        const struct starstruck_key_list_entry *e = &list->keys[i];

        if ((e->usage & usage) == 0u)
            continue;
        if (check_time && (now < e->not_before || now >= e->not_after))
            continue;
        if (written >= capacity)
            break;
        copy_bytes(out[written].key_id, e->key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
        copy_bytes(out[written].public_key, e->public_key, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
        ++written;
    }
    return written;
}
