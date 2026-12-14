#include "boot_verify.h"

#include "monocypher-ed25519.h"

static void zero_bytes(void *dst, size_t size)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;

    while (size-- > 0u)
        *d++ = 0u;
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    uint8_t difference = 0u;
    size_t i;

    for (i = 0; i < size; ++i)
        difference |= (uint8_t)(a[i] ^ b[i]);
    return difference == 0u;
}

void starstruck_boot_key_id(
    const uint8_t public_key[STARSTRUCK_BOOT_PUBLIC_KEY_SIZE],
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE])
{
    uint8_t hash[64];
    size_t i;

    crypto_sha512(hash, public_key, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
    for (i = 0; i < STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE; ++i)
        key_id[i] = hash[i];
}

const struct starstruck_boot_key *starstruck_boot_find_key(
    const struct starstruck_boot_key *keys, size_t key_count,
    const uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE])
{
    uint8_t computed[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    size_t i;

    for (i = 0; i < key_count; ++i) {
        if (!bytes_equal(keys[i].key_id, key_id,
                         STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE))
            continue;
        /* A table entry whose id does not belong to its key is a build
         * mistake; never let it vouch for anything. */
        starstruck_boot_key_id(keys[i].public_key, computed);
        if (bytes_equal(computed, key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE))
            return &keys[i];
    }
    return NULL;
}

enum starstruck_boot_verify_result starstruck_boot_verify_manifest(
    const void *data, size_t size,
    const struct starstruck_boot_key *keys, size_t key_count,
    uint32_t minimum_svn,
    struct starstruck_boot_manifest *out,
    enum starstruck_boot_manifest_result *format_error)
{
    enum starstruck_boot_manifest_result parsed;
    enum starstruck_boot_verify_result result;
    const struct starstruck_boot_key *key;

    if (format_error != NULL)
        *format_error = STARSTRUCK_BOOT_MANIFEST_OK;
    if (out == NULL)
        return STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT;
    if (data == NULL || (keys == NULL && key_count != 0u)) {
        zero_bytes(out, sizeof(*out));
        return STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT;
    }

    parsed = starstruck_boot_manifest_parse(data, size, out);
    if (parsed != STARSTRUCK_BOOT_MANIFEST_OK) {
        if (format_error != NULL)
            *format_error = parsed;
        return parsed == STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT
                   ? STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT
                   : STARSTRUCK_BOOT_VERIFY_ERR_FORMAT;
    }

    key = starstruck_boot_find_key(keys, key_count, out->key_id);
    if (key == NULL) {
        result = STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY;
        goto fail;
    }
    /* The parser guarantees signed_size + signature fill the file exactly. */
    if (crypto_ed25519_check(out->signature, key->public_key,
                             (const uint8_t *)data, out->signed_size) != 0) {
        result = STARSTRUCK_BOOT_VERIFY_ERR_SIGNATURE;
        goto fail;
    }
    if (starstruck_boot_manifest_check_svn(out, minimum_svn) !=
        STARSTRUCK_BOOT_MANIFEST_OK) {
        result = STARSTRUCK_BOOT_VERIFY_ERR_ROLLBACK;
        goto fail;
    }
    return STARSTRUCK_BOOT_VERIFY_OK;

fail:
    zero_bytes(out, sizeof(*out));
    return result;
}

void starstruck_boot_hash_image(
    const void *data, size_t size,
    uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE])
{
    crypto_sha512(hash, (const uint8_t *)data, size);
}

enum starstruck_boot_verify_result starstruck_boot_verify_image(
    const struct starstruck_boot_manifest_entry *entry,
    const void *data, size_t size)
{
    uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE];
    enum starstruck_boot_manifest_result compared;

    if (entry == NULL || (data == NULL && size != 0u))
        return STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT;
    if (size != entry->image_size)
        return STARSTRUCK_BOOT_VERIFY_ERR_IMAGE;
    starstruck_boot_hash_image(data, size, hash);
    compared = starstruck_boot_manifest_check_image(entry, size, hash);
    return compared == STARSTRUCK_BOOT_MANIFEST_OK
               ? STARSTRUCK_BOOT_VERIFY_OK
               : STARSTRUCK_BOOT_VERIFY_ERR_IMAGE;
}
