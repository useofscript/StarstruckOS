/*
 * Boot manifest signature and image checks.
 *
 * Builds on boot_manifest.h, which only checks a manifest's structure. This
 * file adds the cryptography: an Ed25519 signature over the manifest, checked
 * against public keys built into the loader, and SHA-512 hashes of the images
 * the manifest lists. The primitives come from Monocypher (third_party/), see
 * docs/security/CRYPTO_DECISION.md.
 *
 * Nothing here allocates memory or calls the C library, so it links into the
 * UEFI loader and into host tests alike.
 */
#ifndef STARSTRUCK_BOOT_VERIFY_H
#define STARSTRUCK_BOOT_VERIFY_H

#include <stddef.h>
#include <stdint.h>

#include "boot_manifest.h"

#define STARSTRUCK_BOOT_PUBLIC_KEY_SIZE 32u

/* A public key the loader trusts. key_id must equal starstruck_boot_key_id()
 * of public_key; a table entry where it does not is ignored. */
struct starstruck_boot_key {
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    uint8_t public_key[STARSTRUCK_BOOT_PUBLIC_KEY_SIZE];
};

enum starstruck_boot_verify_result {
    STARSTRUCK_BOOT_VERIFY_OK = 0,
    STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT = 1,
    /* The structure check failed; see the format_error output. */
    STARSTRUCK_BOOT_VERIFY_ERR_FORMAT = 2,
    /* No trusted key has the manifest's key_id. */
    STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY = 3,
    /* The signature does not match the manifest and key. */
    STARSTRUCK_BOOT_VERIFY_ERR_SIGNATURE = 4,
    /* Signed correctly, but older than the minimum security version. */
    STARSTRUCK_BOOT_VERIFY_ERR_ROLLBACK = 5,
    /* An image's size or hash differs from its manifest entry. */
    STARSTRUCK_BOOT_VERIFY_ERR_IMAGE = 6,
};

/* key_id is the first 8 bytes of SHA-512(public_key). */
void starstruck_boot_key_id(
    const uint8_t public_key[STARSTRUCK_BOOT_PUBLIC_KEY_SIZE],
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE]);

/*
 * Checks a manifest file completely: structure, then the signature with the
 * trusted key it names, then the security version. Only when this returns
 * STARSTRUCK_BOOT_VERIFY_OK may the caller trust anything in *out. On any
 * failure *out is zeroed.
 *
 * format_error may be NULL. When not NULL it receives the structure check's
 * result (STARSTRUCK_BOOT_MANIFEST_OK unless the result is ERR_FORMAT).
 */
enum starstruck_boot_verify_result starstruck_boot_verify_manifest(
    const void *data, size_t size,
    const struct starstruck_boot_key *keys, size_t key_count,
    uint32_t minimum_svn,
    struct starstruck_boot_manifest *out,
    enum starstruck_boot_manifest_result *format_error);

/*
 * Returns the trusted key whose key_id matches, or NULL. A table entry whose
 * key_id does not belong to its public key is ignored.
 */
const struct starstruck_boot_key *starstruck_boot_find_key(
    const struct starstruck_boot_key *keys, size_t key_count,
    const uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE]);

/* SHA-512 of a whole image in memory. */
void starstruck_boot_hash_image(
    const void *data, size_t size,
    uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE]);

/* Hashes an image in memory and compares it with its manifest entry. */
enum starstruck_boot_verify_result starstruck_boot_verify_image(
    const struct starstruck_boot_manifest_entry *entry,
    const void *data, size_t size);

#endif
