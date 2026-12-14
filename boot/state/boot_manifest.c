#include "boot_manifest.h"

/*
 * Byte layout (all integers little-endian). See docs/security/BOOT_MANIFEST.md.
 *
 * Header, 64 bytes:
 *   0  u32 magic            "SSBM"
 *   4  u16 version          1
 *   6  u16 header_size      64
 *   8  u32 total_size       whole file, signature included
 *  12  u16 entry_count      1..4
 *  14  u16 entry_size       160
 *  16  u32 flags            must be 0
 *  20  u32 reserved         must be 0
 *  24  u8  key_id[8]
 *  32  u32 security_version
 *  36  u32 reserved         must be 0
 *  40  u64 release_id
 *  48  u8  build_id[16]
 *
 * Entry, 160 bytes, entry_count times:
 *   0  u32 role
 *   4  u32 flags            must be 0
 *   8  u64 image_size       1..512 MiB
 *  16  u8  sha512[64]
 *  80  char path[80]        NUL-terminated, NUL-padded
 *
 * Signature, 64 bytes: Ed25519 over every byte before it.
 */

#define HDR_MAGIC 0u
#define HDR_VERSION 4u
#define HDR_HEADER_SIZE 6u
#define HDR_TOTAL_SIZE 8u
#define HDR_ENTRY_COUNT 12u
#define HDR_ENTRY_SIZE 14u
#define HDR_FLAGS 16u
#define HDR_RESERVED0 20u
#define HDR_KEY_ID 24u
#define HDR_SVN 32u
#define HDR_RESERVED1 36u
#define HDR_RELEASE_ID 40u
#define HDR_BUILD_ID 48u

#define ENT_ROLE 0u
#define ENT_FLAGS 4u
#define ENT_IMAGE_SIZE 8u
#define ENT_SHA512 16u
#define ENT_PATH 80u

_Static_assert(HDR_BUILD_ID + STARSTRUCK_BOOT_MANIFEST_BUILD_ID_SIZE ==
               STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE,
               "boot manifest header layout changed");
_Static_assert(ENT_PATH + STARSTRUCK_BOOT_MANIFEST_PATH_SIZE ==
               STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE,
               "boot manifest entry layout changed");

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64(const uint8_t *p)
{
    return (uint64_t)read_u32(p) | ((uint64_t)read_u32(p + 4) << 32);
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
    size_t i;

    for (i = 0; i < n; ++i)
        dst[i] = src[i];
}

static void zero_bytes(void *dst, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;

    for (i = 0; i < n; ++i)
        d[i] = 0u;
}

static int path_char_allowed(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

/*
 * Accepts only absolute ESP paths made of non-empty components of
 * [A-Za-z0-9._-], separated by single backslashes, with no "." or ".."
 * component and no trailing backslash. The field must hold a NUL before its
 * end, and every byte after the first NUL must also be NUL.
 */
static int path_valid(const uint8_t *field)
{
    size_t length = 0;
    size_t i;
    size_t component_start;

    while (length < STARSTRUCK_BOOT_MANIFEST_PATH_SIZE && field[length] != 0u)
        ++length;
    if (length == STARSTRUCK_BOOT_MANIFEST_PATH_SIZE || length < 2u)
        return 0;
    for (i = length; i < STARSTRUCK_BOOT_MANIFEST_PATH_SIZE; ++i)
        if (field[i] != 0u)
            return 0;
    if (field[0] != '\\')
        return 0;

    component_start = 1;
    for (i = 1; i <= length; ++i) {
        if (i == length || field[i] == '\\') {
            const size_t component_length = i - component_start;

            if (component_length == 0u)
                return 0;
            if (component_length == 1u && field[component_start] == '.')
                return 0;
            if (component_length == 2u && field[component_start] == '.' &&
                field[component_start + 1u] == '.')
                return 0;
            component_start = i + 1u;
        } else if (!path_char_allowed(field[i])) {
            return 0;
        }
    }

    return 1;
}

static uint8_t ascii_upper(uint8_t c)
{
    return (c >= 'a' && c <= 'z') ? (uint8_t)(c - ('a' - 'A')) : c;
}

/* The ESP is FAT, which ignores case, so paths are compared without it. */
static int paths_equal_ignoring_case(const char *a, const char *b)
{
    size_t i;

    for (i = 0; i < STARSTRUCK_BOOT_MANIFEST_PATH_SIZE; ++i) {
        const uint8_t ca = ascii_upper((uint8_t)a[i]);
        const uint8_t cb = ascii_upper((uint8_t)b[i]);

        if (ca != cb)
            return 0;
        if (ca == 0u)
            return 1;
    }
    return 1;
}

static enum starstruck_boot_manifest_result parse_entry(
    const uint8_t *raw,
    struct starstruck_boot_manifest_entry *entry)
{
    const uint32_t role = read_u32(raw + ENT_ROLE);
    const uint64_t image_size = read_u64(raw + ENT_IMAGE_SIZE);

    if (role < STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL ||
        role > STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ROLE;
    if (read_u32(raw + ENT_FLAGS) != 0u)
        return STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED;
    if (image_size == 0u ||
        image_size > STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE)
        return STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_SIZE;
    if (!path_valid(raw + ENT_PATH))
        return STARSTRUCK_BOOT_MANIFEST_ERR_PATH;

    entry->role = role;
    entry->image_size = image_size;
    copy_bytes(entry->sha512, raw + ENT_SHA512,
               STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE);
    copy_bytes((uint8_t *)entry->path, raw + ENT_PATH,
               STARSTRUCK_BOOT_MANIFEST_PATH_SIZE);
    return STARSTRUCK_BOOT_MANIFEST_OK;
}

static enum starstruck_boot_manifest_result parse_into(
    const uint8_t *bytes,
    size_t size,
    struct starstruck_boot_manifest *out)
{
    uint32_t entry_count;
    size_t expected_size;
    uint32_t i;
    uint32_t j;
    int have_kernel = 0;

    if (size < STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE ||
        size > STARSTRUCK_BOOT_MANIFEST_MAX_SIZE)
        return STARSTRUCK_BOOT_MANIFEST_ERR_SIZE;
    if (read_u32(bytes + HDR_MAGIC) != STARSTRUCK_BOOT_MANIFEST_MAGIC)
        return STARSTRUCK_BOOT_MANIFEST_ERR_MAGIC;
    if (read_u16(bytes + HDR_VERSION) != STARSTRUCK_BOOT_MANIFEST_VERSION)
        return STARSTRUCK_BOOT_MANIFEST_ERR_VERSION;
    if (read_u16(bytes + HDR_HEADER_SIZE) != STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE ||
        read_u16(bytes + HDR_ENTRY_SIZE) != STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE)
        return STARSTRUCK_BOOT_MANIFEST_ERR_LAYOUT;
    if (read_u32(bytes + HDR_FLAGS) != 0u ||
        read_u32(bytes + HDR_RESERVED0) != 0u ||
        read_u32(bytes + HDR_RESERVED1) != 0u)
        return STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED;

    entry_count = read_u16(bytes + HDR_ENTRY_COUNT);
    if (entry_count == 0u || entry_count > STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ENTRY_COUNT;

    /* Cannot overflow: entry_count is at most MAX_ENTRIES. */
    expected_size = STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE +
                    (size_t)entry_count * STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE +
                    STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE;
    if (read_u32(bytes + HDR_TOTAL_SIZE) != expected_size ||
        size != expected_size)
        return STARSTRUCK_BOOT_MANIFEST_ERR_SIZE;

    for (i = 0; i < entry_count; ++i) {
        const uint8_t *raw = bytes + STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE +
                             (size_t)i * STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE;
        const enum starstruck_boot_manifest_result result =
            parse_entry(raw, &out->entries[i]);

        if (result != STARSTRUCK_BOOT_MANIFEST_OK)
            return result;
        for (j = 0; j < i; ++j) {
            if (out->entries[j].role == out->entries[i].role)
                return STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_ROLE;
            if (paths_equal_ignoring_case(out->entries[j].path,
                                          out->entries[i].path))
                return STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_PATH;
        }
        if (out->entries[i].role == STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL)
            have_kernel = 1;
    }
    if (!have_kernel)
        return STARSTRUCK_BOOT_MANIFEST_ERR_NO_KERNEL;

    out->version = STARSTRUCK_BOOT_MANIFEST_VERSION;
    copy_bytes(out->key_id, bytes + HDR_KEY_ID,
               STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    out->security_version = read_u32(bytes + HDR_SVN);
    out->release_id = read_u64(bytes + HDR_RELEASE_ID);
    copy_bytes(out->build_id, bytes + HDR_BUILD_ID,
               STARSTRUCK_BOOT_MANIFEST_BUILD_ID_SIZE);
    out->entry_count = entry_count;
    out->signed_size = expected_size - STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE;
    copy_bytes(out->signature, bytes + out->signed_size,
               STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE);
    return STARSTRUCK_BOOT_MANIFEST_OK;
}

enum starstruck_boot_manifest_result starstruck_boot_manifest_parse(
    const void *data,
    size_t size,
    struct starstruck_boot_manifest *out)
{
    enum starstruck_boot_manifest_result result;

    if (out == NULL)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT;
    zero_bytes(out, sizeof(*out));
    if (data == NULL)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT;

    result = parse_into((const uint8_t *)data, size, out);
    if (result != STARSTRUCK_BOOT_MANIFEST_OK)
        zero_bytes(out, sizeof(*out));
    return result;
}

enum starstruck_boot_manifest_result starstruck_boot_manifest_check_svn(
    const struct starstruck_boot_manifest *manifest,
    uint32_t minimum_svn)
{
    if (manifest == NULL || manifest->entry_count == 0u)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT;
    if (manifest->security_version < minimum_svn)
        return STARSTRUCK_BOOT_MANIFEST_ERR_SVN_TOO_LOW;
    return STARSTRUCK_BOOT_MANIFEST_OK;
}

const struct starstruck_boot_manifest_entry *starstruck_boot_manifest_find(
    const struct starstruck_boot_manifest *manifest,
    uint32_t role)
{
    uint32_t i;

    if (manifest == NULL ||
        manifest->entry_count > STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES)
        return NULL;
    for (i = 0; i < manifest->entry_count; ++i)
        if (manifest->entries[i].role == role)
            return &manifest->entries[i];
    return NULL;
}

enum starstruck_boot_manifest_result starstruck_boot_manifest_check_image(
    const struct starstruck_boot_manifest_entry *entry,
    uint64_t image_size,
    const uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE])
{
    uint8_t difference = 0u;
    size_t i;

    if (entry == NULL || sha512 == NULL)
        return STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT;
    for (i = 0; i < STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE; ++i)
        difference |= (uint8_t)(entry->sha512[i] ^ sha512[i]);
    if (difference != 0u || entry->image_size != image_size)
        return STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_MISMATCH;
    return STARSTRUCK_BOOT_MANIFEST_OK;
}
