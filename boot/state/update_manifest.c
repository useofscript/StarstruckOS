#include "update_manifest.h"

#include "monocypher-ed25519.h"
#include "monocypher.h"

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

/* Plain lower-case file name: [a-z0-9._-], 1..79 chars, NUL-padded,
 * not starting with '.', so it can never climb out of the slot. */
static int name_ok(const uint8_t *field)
{
    size_t len = 0;
    size_t i;

    while (len < STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE && field[len] != 0u)
        ++len;
    if (len == 0u || len >= STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE)
        return 0;
    if (field[0] == '.')
        return 0;
    for (i = 0; i < len; ++i) {
        const uint8_t c = field[i];

        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '_' || c == '-'))
            return 0;
    }
    return all_zero(field + len, STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE - len);
}

static int names_equal(const char *a, const char *b)
{
    size_t i;

    for (i = 0; i < STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE; ++i) {
        if (a[i] != b[i])
            return 0;
        if (a[i] == '\0')
            return 1;
    }
    return 1;
}

enum starstruck_update_manifest_result starstruck_update_manifest_parse(
    const void *data, size_t size, struct starstruck_update_manifest *out)
{
    const uint8_t *in = (const uint8_t *)data;
    struct starstruck_update_manifest m;
    uint32_t count;
    uint32_t boot_manifests = 0;
    uint32_t kernels = 0;
    uint32_t initrds = 0;
    uint32_t definitions = 0;
    uint16_t kind;
    size_t expected;
    uint32_t i;
    uint32_t j;

    if (out == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (data == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    if (size < STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE +
                   STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE ||
        size > STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_SIZE;
    if (get32(in) != STARSTRUCK_UPDATE_MANIFEST_MAGIC)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_MAGIC;
    if (get16(in + 4) != STARSTRUCK_UPDATE_MANIFEST_VERSION)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_VERSION;
    if (get16(in + 6) != STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE ||
        get16(in + 14) != STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_LAYOUT;
    if (get32(in + 16) != 0u || !all_zero(in + 68, 12))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED;
    kind = get16(in + 66);
    if (kind != STARSTRUCK_UPDATE_BUNDLE_SYSTEM &&
        kind != STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_KIND;
    count = get16(in + 12);
    if (count > STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES ||
        (kind == STARSTRUCK_UPDATE_BUNDLE_SYSTEM && count < 2u) ||
        (kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS && count != 1u))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT;
    expected = STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE +
               (size_t)count * STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE +
               STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE;
    if (get32(in + 8) != expected || size != expected)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_SIZE;

    clear_bytes(&m, sizeof(m));
    m.security_version = get32(in + 20);
    copy_bytes(m.key_id, in + 24, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    m.release_id = get64(in + 32);
    m.minimum_from_release = get64(in + 40);
    m.issued_at = get64(in + 48);
    m.expires_at = get64(in + 56);
    m.slot_layout_version = get16(in + 64);
    m.bundle_kind = kind;
    m.entry_count = count;
    if (m.expires_at <= m.issued_at)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_TIMES;
    /* A definitions bundle is not a release: no SVN, upgrade path or slot
     * layout, and its version (release_id) must be set. */
    if (kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS &&
        (m.security_version != 0u || m.minimum_from_release != 0u ||
         m.slot_layout_version != 0u || m.release_id == 0u))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_KIND;

    for (i = 0; i < count; ++i) {
        const uint8_t *p = in + STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE +
                           (size_t)i * STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE;
        struct starstruck_update_manifest_entry *e = &m.entries[i];

        e->role = get32(p);
        if (get32(p + 4) != 0u)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED;
        switch (e->role) {
        case STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST: ++boot_manifests; break;
        case STARSTRUCK_UPDATE_FILE_KERNEL: ++kernels; break;
        case STARSTRUCK_UPDATE_FILE_INITRD: ++initrds; break;
        case STARSTRUCK_UPDATE_FILE_SYSTEM: break;
        case STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS: ++definitions; break;
        default: return STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE;
        }
        if (kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS &&
            e->role != STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE;
        e->file_size = get64(p + 8);
        if (e->file_size == 0u ||
            e->file_size > STARSTRUCK_UPDATE_MANIFEST_MAX_FILE_SIZE ||
            (e->role == STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST &&
             e->file_size > STARSTRUCK_BOOT_MANIFEST_MAX_SIZE) ||
            (e->role == STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS &&
             (e->file_size > STARSTRUCK_UPDATE_DEFINITIONS_MAX_SIZE ||
              e->file_size < STARSTRUCK_UPDATE_DEFINITIONS_HEADER_SIZE)))
            return STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE;
        copy_bytes(e->sha512, p + 16, STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE);
        if (!name_ok(p + 80))
            return STARSTRUCK_UPDATE_MANIFEST_ERR_NAME;
        copy_bytes(e->name, p + 80, STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE);
        /* "wraith.defs" is the definitions file and nothing else. */
        if ((e->role == STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS) !=
            names_equal(e->name, STARSTRUCK_UPDATE_DEFINITIONS_NAME))
            return STARSTRUCK_UPDATE_MANIFEST_ERR_NAME;
        for (j = 0; j < i; ++j)
            if (names_equal(m.entries[j].name, e->name))
                return STARSTRUCK_UPDATE_MANIFEST_ERR_DUPLICATE_NAME;
    }
    if (boot_manifests > 1u || kernels > 1u || initrds > 1u || definitions > 1u)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE;
    if (kind == STARSTRUCK_UPDATE_BUNDLE_SYSTEM &&
        (boot_manifests != 1u || kernels != 1u))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE;

    m.signed_size = size - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE;
    copy_bytes(m.signature, in + m.signed_size, STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE);
    copy_bytes(out, &m, sizeof(m));
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

static enum starstruck_update_manifest_result check_rules(
    const struct starstruck_update_manifest *m,
    const struct starstruck_update_context *c)
{
    if (!c->allow_stale) {
        if (c->now == 0u)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_CLOCK_UNKNOWN;
        if (c->now >= m->expires_at)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED;
        if (m->issued_at > c->now &&
            m->issued_at - c->now > CLOCK_SKEW_SECONDS)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_YET_VALID;
    }
    if (m->bundle_kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS) {
        /* Definitions may only go up (WRAITH.md §5.3). */
        if (m->release_id <= c->installed_definitions_version)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER;
        return STARSTRUCK_UPDATE_MANIFEST_OK;
    }
    if (m->security_version < c->minimum_svn)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ROLLBACK;
    if (m->release_id <= c->installed_release_id)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER;
    if (c->installed_release_id < m->minimum_from_release)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_UPGRADE_PATH;
    if (m->slot_layout_version > c->slot_layout_version)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_SLOT_LAYOUT;
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

enum starstruck_update_manifest_result starstruck_update_manifest_verify(
    const void *data, size_t size,
    const struct starstruck_update_context *context,
    struct starstruck_update_manifest *out)
{
    struct starstruck_update_manifest m;
    const struct starstruck_boot_key *key;
    enum starstruck_update_manifest_result result;

    if (out == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (context == NULL || (context->keys == NULL && context->key_count != 0u))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;

    result = starstruck_update_manifest_parse(data, size, &m);
    if (result != STARSTRUCK_UPDATE_MANIFEST_OK)
        return result;
    key = starstruck_boot_find_key(context->keys, context->key_count, m.key_id);
    if (key == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY;
    if (crypto_ed25519_check(m.signature, key->public_key,
                             (const uint8_t *)data, m.signed_size) != 0)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_SIGNATURE;
    result = check_rules(&m, context);
    if (result != STARSTRUCK_UPDATE_MANIFEST_OK)
        return result;
    copy_bytes(out, &m, sizeof(m));
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

enum starstruck_update_manifest_result starstruck_update_manifest_check_file(
    const struct starstruck_update_manifest_entry *entry,
    uint64_t file_size,
    const uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE])
{
    int hash_differs;

    if (entry == NULL || sha512 == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    hash_differs = crypto_verify64(entry->sha512, sha512);
    if (file_size != entry->file_size || hash_differs != 0)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH;
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

enum starstruck_update_manifest_result starstruck_update_manifest_check_file_data(
    const struct starstruck_update_manifest_entry *entry,
    const void *data, size_t size)
{
    uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE];
    enum starstruck_update_manifest_result result;

    if (entry == NULL || (data == NULL && size != 0u))
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    starstruck_boot_hash_image(data, size, hash);
    result = starstruck_update_manifest_check_file(entry, (uint64_t)size, hash);
    clear_bytes(hash, sizeof(hash));
    return result;
}

const struct starstruck_update_manifest_entry *starstruck_update_manifest_find(
    const struct starstruck_update_manifest *manifest, uint32_t role)
{
    uint32_t i;

    if (manifest == NULL)
        return NULL;
    for (i = 0; i < manifest->entry_count && i < STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES; ++i)
        if (manifest->entries[i].role == role)
            return &manifest->entries[i];
    return NULL;
}

enum starstruck_update_manifest_result starstruck_update_manifest_check_boot_manifest(
    const struct starstruck_update_manifest *update,
    const void *boot_manifest, size_t size,
    const struct starstruck_update_context *context)
{
    const struct starstruck_update_manifest_entry *entry;
    struct starstruck_boot_manifest boot;
    enum starstruck_boot_manifest_result format_error;
    enum starstruck_update_manifest_result result;

    if (update == NULL || context == NULL || boot_manifest == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    entry = starstruck_update_manifest_find(update, STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST);
    if (entry == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE;
    result = starstruck_update_manifest_check_file_data(entry, boot_manifest, size);
    if (result != STARSTRUCK_UPDATE_MANIFEST_OK)
        return result;
    if (starstruck_boot_verify_manifest(boot_manifest, size, context->keys,
                                        context->key_count, context->minimum_svn,
                                        &boot, &format_error) !=
        STARSTRUCK_BOOT_VERIFY_OK)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST;
    if (boot.security_version != update->security_version ||
        boot.release_id != update->release_id)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST;
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

enum starstruck_update_manifest_result starstruck_update_manifest_check_definitions(
    const struct starstruck_update_manifest *update,
    const void *definitions, size_t size, uint64_t *version)
{
    const struct starstruck_update_manifest_entry *entry;
    const uint8_t *in = (const uint8_t *)definitions;
    enum starstruck_update_manifest_result result;
    uint64_t found;

    if (version != NULL)
        *version = 0u;
    if (update == NULL || definitions == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT;
    entry = starstruck_update_manifest_find(update, STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS);
    if (entry == NULL)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE;
    result = starstruck_update_manifest_check_file_data(entry, definitions, size);
    if (result != STARSTRUCK_UPDATE_MANIFEST_OK)
        return result;
    /* Header of the "SSWD" format (WRAITH.md §4): magic, format version,
     * header size, definitions version, and total size at offset 48. */
    if (size < STARSTRUCK_UPDATE_DEFINITIONS_HEADER_SIZE ||
        get32(in) != STARSTRUCK_UPDATE_DEFINITIONS_MAGIC ||
        get16(in + 4) != STARSTRUCK_UPDATE_DEFINITIONS_FORMAT ||
        get16(in + 6) != STARSTRUCK_UPDATE_DEFINITIONS_HEADER_SIZE ||
        (uint64_t)get32(in + 48) != (uint64_t)size)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS;
    found = get64(in + 8);
    if (found == 0u)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS;
    if (update->bundle_kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS &&
        found != update->release_id)
        return STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS;
    if (version != NULL)
        *version = found;
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}
