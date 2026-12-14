#ifndef STARSTRUCK_BOOT_MANIFEST_H
#define STARSTRUCK_BOOT_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

/*
 * Signed boot manifest: format checker.
 *
 * The boot manifest is a small file on the EFI System Partition that lists
 * the kernel, optional initrd and recovery image, each with its exact size
 * and SHA-512 hash, plus a security version number (SVN) for anti-rollback
 * and an Ed25519 signature over everything before the signature.
 * See docs/security/BOOT_MANIFEST.md and docs/security/SECURITY_DESIGN.md §4.
 *
 * This module only checks the manifest's STRUCTURE. It does not verify the
 * signature or compute any hash: those need a maintained cryptography
 * library, chosen in a separate decision record. Until the signature is
 * verified, a manifest that parses successfully is still untrusted.
 *
 * The parser reads the input byte by byte in little-endian order, never
 * casts the buffer to a structure, never allocates, and uses no C library
 * functions, so it can be linked into the freestanding UEFI loader.
 */

#define STARSTRUCK_BOOT_MANIFEST_MAGIC 0x4D425353u /* "SSBM" little-endian */
#define STARSTRUCK_BOOT_MANIFEST_VERSION 1u
#define STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE 64u
#define STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE 160u
#define STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES 4u
#define STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE 64u
#define STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE 8u
#define STARSTRUCK_BOOT_MANIFEST_BUILD_ID_SIZE 16u
#define STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE 64u
#define STARSTRUCK_BOOT_MANIFEST_PATH_SIZE 80u
/* Largest image any entry may describe: 512 MiB. */
#define STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE (UINT64_C(512) << 20)
#define STARSTRUCK_BOOT_MANIFEST_MAX_SIZE \
    (STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE + \
     STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES * STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE + \
     STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE)

enum starstruck_boot_manifest_role {
    STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL = 1,
    STARSTRUCK_BOOT_MANIFEST_ROLE_INITRD = 2,
    STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY = 3
};

/* Results. Zero is success; every failure has its own stable code so the
 * boot menu and logs can say exactly what was wrong. */
enum starstruck_boot_manifest_result {
    STARSTRUCK_BOOT_MANIFEST_OK = 0,
    STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT = 1,
    STARSTRUCK_BOOT_MANIFEST_ERR_SIZE = 2,
    STARSTRUCK_BOOT_MANIFEST_ERR_MAGIC = 3,
    STARSTRUCK_BOOT_MANIFEST_ERR_VERSION = 4,
    STARSTRUCK_BOOT_MANIFEST_ERR_LAYOUT = 5,
    STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED = 6,
    STARSTRUCK_BOOT_MANIFEST_ERR_ENTRY_COUNT = 7,
    STARSTRUCK_BOOT_MANIFEST_ERR_ROLE = 8,
    STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_ROLE = 9,
    STARSTRUCK_BOOT_MANIFEST_ERR_NO_KERNEL = 10,
    STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_SIZE = 11,
    STARSTRUCK_BOOT_MANIFEST_ERR_PATH = 12,
    STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_PATH = 13,
    STARSTRUCK_BOOT_MANIFEST_ERR_SVN_TOO_LOW = 14,
    STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_MISMATCH = 15
};

struct starstruck_boot_manifest_entry {
    uint32_t role;
    uint64_t image_size;
    uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE];
    /* NUL-terminated ESP path such as "\EFI\STARSTRUCK\KERNEL.ELF". */
    char path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE];
};

/* A parsed manifest. Every field is a copy; nothing points into the input. */
struct starstruck_boot_manifest {
    uint16_t version;
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    uint32_t security_version;
    uint64_t release_id;
    uint8_t build_id[STARSTRUCK_BOOT_MANIFEST_BUILD_ID_SIZE];
    uint32_t entry_count;
    struct starstruck_boot_manifest_entry entries[STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES];
    /* The signature covers bytes [0, signed_size) of the input. */
    size_t signed_size;
    uint8_t signature[STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE];
};

/*
 * Checks the structure of a manifest held in [data, data + size) and, on
 * success, copies its fields into *out. On failure *out is zeroed.
 * The whole buffer must be exactly one manifest: no trailing bytes.
 */
enum starstruck_boot_manifest_result starstruck_boot_manifest_parse(
    const void *data,
    size_t size,
    struct starstruck_boot_manifest *out);

/* Anti-rollback: fails if the manifest's SVN is below minimum_svn. */
enum starstruck_boot_manifest_result starstruck_boot_manifest_check_svn(
    const struct starstruck_boot_manifest *manifest,
    uint32_t minimum_svn);

/* Returns the entry with the given role, or NULL if there is none. */
const struct starstruck_boot_manifest_entry *starstruck_boot_manifest_find(
    const struct starstruck_boot_manifest *manifest,
    uint32_t role);

/*
 * Compares a loaded image's size and SHA-512 (computed by the caller) with
 * a manifest entry. The hash comparison takes the same time whether or not
 * the hashes match.
 */
enum starstruck_boot_manifest_result starstruck_boot_manifest_check_image(
    const struct starstruck_boot_manifest_entry *entry,
    uint64_t image_size,
    const uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE]);

#endif
