#ifndef STARSTRUCK_KEY_LIST_H
#define STARSTRUCK_KEY_LIST_H

#include <stddef.h>
#include <stdint.h>

#include "boot_verify.h"

/*
 * Signed key list: which release signing keys the offline root key allows
 * right now (docs/security/KEY_LIST.md, SECURITY_DESIGN.md §5.2).
 *
 * The root key never signs releases. It signs only this short list, kept
 * offline. Each listed key may sign some kinds of files (boot manifests,
 * system updates, WRAITH definitions) during a time window. A key is
 * withdrawn early by signing a new list with a higher sequence number that
 * leaves it out; the machine stores the highest sequence it has accepted,
 * so an older list that still names the key is refused.
 *
 * Same rules as the other manifests: byte-by-byte little-endian parsing, no
 * allocation, no C library. Uses Monocypher through boot_verify.h.
 */

#define STARSTRUCK_KEY_LIST_MAGIC 0x4C4B5353u /* "SSKL" little-endian */
#define STARSTRUCK_KEY_LIST_VERSION 1u
#define STARSTRUCK_KEY_LIST_HEADER_SIZE 64u
#define STARSTRUCK_KEY_LIST_ENTRY_SIZE 64u
#define STARSTRUCK_KEY_LIST_MAX_KEYS 16u
#define STARSTRUCK_KEY_LIST_SIGNATURE_SIZE 64u
#define STARSTRUCK_KEY_LIST_MAX_SIZE \
    (STARSTRUCK_KEY_LIST_HEADER_SIZE + \
     STARSTRUCK_KEY_LIST_MAX_KEYS * STARSTRUCK_KEY_LIST_ENTRY_SIZE + \
     STARSTRUCK_KEY_LIST_SIGNATURE_SIZE)

/* What a listed key may sign. */
#define STARSTRUCK_KEY_USE_BOOT 0x1u        /* boot manifests */
#define STARSTRUCK_KEY_USE_UPDATE 0x2u      /* system update bundles */
#define STARSTRUCK_KEY_USE_DEFINITIONS 0x4u /* WRAITH definitions bundles */
#define STARSTRUCK_KEY_USE_KNOWN 0x7u

enum starstruck_key_list_result {
    STARSTRUCK_KEY_LIST_OK = 0,
    STARSTRUCK_KEY_LIST_ERR_ARGUMENT = 1,
    /* Structure problems. */
    STARSTRUCK_KEY_LIST_ERR_SIZE = 2,
    STARSTRUCK_KEY_LIST_ERR_MAGIC = 3,
    STARSTRUCK_KEY_LIST_ERR_VERSION = 4,
    STARSTRUCK_KEY_LIST_ERR_LAYOUT = 5,
    STARSTRUCK_KEY_LIST_ERR_RESERVED = 6,
    STARSTRUCK_KEY_LIST_ERR_KEY_COUNT = 7,
    STARSTRUCK_KEY_LIST_ERR_USAGE = 8,     /* no use, or an unknown use bit */
    STARSTRUCK_KEY_LIST_ERR_WINDOW = 9,    /* key's not_after not after not_before */
    STARSTRUCK_KEY_LIST_ERR_DUPLICATE = 10,
    STARSTRUCK_KEY_LIST_ERR_ROOT_LISTED = 11, /* the root key may not sign releases */
    STARSTRUCK_KEY_LIST_ERR_TIMES = 12,    /* list expires before it was issued */
    STARSTRUCK_KEY_LIST_ERR_SEQUENCE_ZERO = 13,
    /* Trust problems. */
    STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT = 20,
    STARSTRUCK_KEY_LIST_ERR_SIGNATURE = 21,
    /* Signed, but not right for this machine now. */
    STARSTRUCK_KEY_LIST_ERR_OLDER = 30,    /* sequence below the stored one */
    STARSTRUCK_KEY_LIST_ERR_CLOCK_UNKNOWN = 31,
    STARSTRUCK_KEY_LIST_ERR_EXPIRED = 32,
    STARSTRUCK_KEY_LIST_ERR_NOT_YET_VALID = 33
};

struct starstruck_key_list_entry {
    uint8_t public_key[STARSTRUCK_BOOT_PUBLIC_KEY_SIZE];
    uint8_t key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE]; /* computed, not stored */
    uint64_t not_before; /* seconds since 1970 */
    uint64_t not_after;
    uint32_t usage;      /* STARSTRUCK_KEY_USE_* bits */
};

struct starstruck_key_list {
    uint64_t sequence;   /* only goes up; leaving a key out withdraws it */
    uint64_t issued_at;
    uint64_t expires_at;
    uint8_t root_key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    uint32_t key_count;
    struct starstruck_key_list_entry keys[STARSTRUCK_KEY_LIST_MAX_KEYS];
    size_t signed_size;
    uint8_t signature[STARSTRUCK_KEY_LIST_SIGNATURE_SIZE];
};

struct starstruck_key_list_policy {
    const struct starstruck_boot_key *roots; /* pinned root public keys */
    size_t root_count;
    uint64_t minimum_sequence;  /* highest sequence accepted before, 0 if none */
    /*
     * 1 to apply the time rules (list freshness, key windows), as the
     * updater does. The loader sets 0: a wrong PC clock must never stop a
     * machine from booting; withdrawal works through the sequence instead.
     */
    int check_time;
    uint64_t now;               /* seconds since 1970, 0 if unknown */
};

/* Structure only. On failure *out is zeroed. Nothing here is trusted yet. */
enum starstruck_key_list_result starstruck_key_list_parse(
    const void *data, size_t size, struct starstruck_key_list *out);

/*
 * Full check: structure, pinned root, signature, sequence, then (with
 * check_time) freshness. *out is filled only on success, zeroed otherwise.
 */
enum starstruck_key_list_result starstruck_key_list_verify(
    const void *data, size_t size,
    const struct starstruck_key_list_policy *policy,
    struct starstruck_key_list *out);

/*
 * Fills out[] with the listed keys that may sign `usage` (one
 * STARSTRUCK_KEY_USE_* bit), in the form the boot and update checkers take
 * as their trusted keys. With check_time, only keys whose window holds `now`
 * (not_before <= now < not_after) are given. Returns how many were written.
 */
size_t starstruck_key_list_keys_for(
    const struct starstruck_key_list *list, uint32_t usage,
    int check_time, uint64_t now,
    struct starstruck_boot_key *out, size_t capacity);

#endif
