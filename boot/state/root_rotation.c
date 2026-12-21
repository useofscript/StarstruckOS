#include "root_rotation.h"

#include "monocypher-ed25519.h"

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

/*
 * Layout (little-endian), 208 bytes:
 *   0 magic, 4 version u16, 6 total size u16, 8 number u64, 16 issued_at u64,
 *   24 old root key id [8], 32 new root public key [32], 64 reserved [16],
 *   80 old root's signature over bytes 0..79,
 *   144 new root's signature over bytes 0..79.
 */
enum starstruck_root_rotation_result starstruck_root_rotation_parse(
    const void *data, size_t size, struct starstruck_root_rotation *out)
{
    const uint8_t *in = (const uint8_t *)data;
    struct starstruck_root_rotation r;
    size_t i;

    if (out == NULL)
        return STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (data == NULL)
        return STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT;
    if (size != STARSTRUCK_ROOT_ROTATION_SIZE)
        return STARSTRUCK_ROOT_ROTATION_ERR_SIZE;
    if (get32(in) != STARSTRUCK_ROOT_ROTATION_MAGIC)
        return STARSTRUCK_ROOT_ROTATION_ERR_MAGIC;
    if (get16(in + 4) != STARSTRUCK_ROOT_ROTATION_VERSION)
        return STARSTRUCK_ROOT_ROTATION_ERR_VERSION;
    if (get16(in + 6) != STARSTRUCK_ROOT_ROTATION_SIZE)
        return STARSTRUCK_ROOT_ROTATION_ERR_SIZE;
    for (i = 64; i < STARSTRUCK_ROOT_ROTATION_BODY_SIZE; ++i)
        if (in[i] != 0u)
            return STARSTRUCK_ROOT_ROTATION_ERR_RESERVED;

    clear_bytes(&r, sizeof(r));
    r.number = get64(in + 8);
    r.issued_at = get64(in + 16);
    copy_bytes(r.old_root_key_id, in + 24, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    copy_bytes(r.new_root.public_key, in + 32, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
    starstruck_boot_key_id(r.new_root.public_key, r.new_root.key_id);
    if (r.number == 0u)
        return STARSTRUCK_ROOT_ROTATION_ERR_NUMBER_ZERO;
    if (bytes_equal(r.new_root.key_id, r.old_root_key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE))
        return STARSTRUCK_ROOT_ROTATION_ERR_SAME_KEY;
    copy_bytes(out, &r, sizeof(r));
    return STARSTRUCK_ROOT_ROTATION_OK;
}

enum starstruck_root_rotation_result starstruck_root_rotation_verify(
    const void *data, size_t size,
    const struct starstruck_boot_key *current, uint64_t stored_number,
    struct starstruck_root_rotation *out)
{
    struct starstruck_root_rotation r;
    const uint8_t *in = (const uint8_t *)data;
    enum starstruck_root_rotation_result result;

    if (out == NULL)
        return STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    if (current == NULL)
        return STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT;
    result = starstruck_root_rotation_parse(data, size, &r);
    if (result != STARSTRUCK_ROOT_ROTATION_OK)
        return result;
    /* The current root must be well formed and be the one named. */
    if (starstruck_boot_find_key(current, 1, r.old_root_key_id) == NULL)
        return STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT;
    if (r.number <= stored_number)
        return STARSTRUCK_ROOT_ROTATION_ERR_OLDER;
    if (crypto_ed25519_check(in + STARSTRUCK_ROOT_ROTATION_BODY_SIZE, current->public_key,
                             in, STARSTRUCK_ROOT_ROTATION_BODY_SIZE) != 0)
        return STARSTRUCK_ROOT_ROTATION_ERR_OLD_SIGNATURE;
    if (crypto_ed25519_check(in + STARSTRUCK_ROOT_ROTATION_BODY_SIZE +
                                 STARSTRUCK_ROOT_ROTATION_SIGNATURE_SIZE,
                             r.new_root.public_key, in,
                             STARSTRUCK_ROOT_ROTATION_BODY_SIZE) != 0)
        return STARSTRUCK_ROOT_ROTATION_ERR_NEW_SIGNATURE;
    copy_bytes(out, &r, sizeof(r));
    return STARSTRUCK_ROOT_ROTATION_OK;
}
