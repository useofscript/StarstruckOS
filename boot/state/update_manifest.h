#ifndef STARSTRUCK_UPDATE_MANIFEST_H
#define STARSTRUCK_UPDATE_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

#include "boot_verify.h"

/*
 * Signed update manifest: the one file that says what a base-system update
 * bundle contains (docs/security/UPDATE_MANIFEST.md, SECURITY_DESIGN.md §5.1).
 *
 * The updater checks it completely, then checks every file against it,
 * BEFORE anything is written to the spare slot (update_slots.h). Trust comes
 * only from the Ed25519 signature; where the bundle came from (USB stick,
 * file, later a download) does not matter.
 *
 * Same family and rules as the boot manifest: byte-by-byte little-endian
 * parsing, no allocation, no C library, so any part of the system can link
 * it. Uses Monocypher through boot_verify.h.
 */

#define STARSTRUCK_UPDATE_MANIFEST_MAGIC 0x4D555353u /* "SSUM" little-endian */
#define STARSTRUCK_UPDATE_MANIFEST_VERSION 1u
#define STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE 80u
#define STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE 160u
#define STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES 8u
#define STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE 64u
#define STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE 80u
/* Largest file an entry may describe: 1 GiB. */
#define STARSTRUCK_UPDATE_MANIFEST_MAX_FILE_SIZE (UINT64_C(1) << 30)
#define STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE \
    (STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE + \
     STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES * STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE + \
     STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE)

enum starstruck_update_file_role {
    STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST = 1, /* the new release's boot.manifest */
    STARSTRUCK_UPDATE_FILE_KERNEL = 2,
    STARSTRUCK_UPDATE_FILE_INITRD = 3,
    STARSTRUCK_UPDATE_FILE_SYSTEM = 4         /* other files of the release */
};

enum starstruck_update_manifest_result {
    STARSTRUCK_UPDATE_MANIFEST_OK = 0,
    STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT = 1,
    /* Structure problems. */
    STARSTRUCK_UPDATE_MANIFEST_ERR_SIZE = 2,
    STARSTRUCK_UPDATE_MANIFEST_ERR_MAGIC = 3,
    STARSTRUCK_UPDATE_MANIFEST_ERR_VERSION = 4,
    STARSTRUCK_UPDATE_MANIFEST_ERR_LAYOUT = 5,
    STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED = 6,
    STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT = 7,
    STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE = 8,
    STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE = 9,  /* no boot manifest or kernel */
    STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE = 10,
    STARSTRUCK_UPDATE_MANIFEST_ERR_NAME = 11,
    STARSTRUCK_UPDATE_MANIFEST_ERR_DUPLICATE_NAME = 12,
    STARSTRUCK_UPDATE_MANIFEST_ERR_TIMES = 13,       /* expires before it was issued */
    /* Trust problems. */
    STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY = 20,
    STARSTRUCK_UPDATE_MANIFEST_ERR_SIGNATURE = 21,
    /* Signed, but not right for this machine now. */
    STARSTRUCK_UPDATE_MANIFEST_ERR_CLOCK_UNKNOWN = 30,
    STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED = 31,
    STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_YET_VALID = 32,
    STARSTRUCK_UPDATE_MANIFEST_ERR_ROLLBACK = 33,     /* SVN below the minimum */
    STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER = 34,    /* not newer than what is installed */
    STARSTRUCK_UPDATE_MANIFEST_ERR_UPGRADE_PATH = 35, /* installed release too old for it */
    STARSTRUCK_UPDATE_MANIFEST_ERR_SLOT_LAYOUT = 36,  /* needs a newer slot layout */
    /* File checks. */
    STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH = 40,
    STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST = 41 /* embedded boot manifest disagrees */
};

struct starstruck_update_manifest_entry {
    uint32_t role;
    uint64_t file_size;
    uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE];
    /* NUL-terminated plain file name inside the slot, e.g. "kernel.elf". */
    char name[STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE];
};

struct starstruck_update_manifest {
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    uint32_t security_version;
    uint16_t slot_layout_version;
    uint64_t release_id;
    uint64_t minimum_from_release; /* installed release must be at least this */
    uint64_t issued_at;            /* seconds since 1970-01-01 UTC */
    uint64_t expires_at;
    uint32_t entry_count;
    struct starstruck_update_manifest_entry entries[STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES];
    size_t signed_size;
    uint8_t signature[STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE];
};

/* What the machine knows about itself when it checks an update. */
struct starstruck_update_context {
    const struct starstruck_boot_key *keys;
    size_t key_count;
    uint32_t minimum_svn;          /* from update_slots.h */
    uint64_t installed_release_id; /* release in the default slot */
    uint16_t slot_layout_version;  /* newest slot layout this system can write */
    uint64_t now;                  /* seconds since 1970, 0 if the clock is unknown */
    /*
     * Set only when the user chose, on this machine, to install a bundle
     * whose freshness window has passed (for example an old USB stick while
     * offline). It never allows a lower SVN or an older release.
     */
    int allow_stale;
};

/* Structure only. On failure *out is zeroed. Nothing here is trusted yet. */
enum starstruck_update_manifest_result starstruck_update_manifest_parse(
    const void *data, size_t size, struct starstruck_update_manifest *out);

/*
 * Full check: structure, trusted key, signature, then the rules for this
 * machine (freshness, SVN, newer release, upgrade path, slot layout).
 * *out is filled only on success and zeroed on any failure.
 */
enum starstruck_update_manifest_result starstruck_update_manifest_verify(
    const void *data, size_t size,
    const struct starstruck_update_context *context,
    struct starstruck_update_manifest *out);

/* Compares a file's size and SHA-512 (computed by the caller, for example
 * while streaming it) with its entry, in constant time. */
enum starstruck_update_manifest_result starstruck_update_manifest_check_file(
    const struct starstruck_update_manifest_entry *entry,
    uint64_t file_size,
    const uint8_t sha512[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE]);

/* Same, hashing a file that is already in memory. */
enum starstruck_update_manifest_result starstruck_update_manifest_check_file_data(
    const struct starstruck_update_manifest_entry *entry,
    const void *data, size_t size);

/*
 * The bundle carries the new release's boot manifest. Checks that it is a
 * valid boot manifest signed by a trusted key, with the same SVN and release
 * id as the update manifest, so the release will boot after it is installed.
 */
enum starstruck_update_manifest_result starstruck_update_manifest_check_boot_manifest(
    const struct starstruck_update_manifest *update,
    const void *boot_manifest, size_t size,
    const struct starstruck_update_context *context);

/* Returns the first entry with the role, or NULL. */
const struct starstruck_update_manifest_entry *starstruck_update_manifest_find(
    const struct starstruck_update_manifest *manifest, uint32_t role);

#endif
