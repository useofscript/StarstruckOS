/*
 * Tests for the signed key list (boot/state/key_list.c).
 * Throwaway keys from fixed seeds only; no real key is in the repository.
 */
#include "boot_manifest_writer.h"
#include "boot_verify.h"
#include "key_list.h"
#include "key_list_writer.h"
#include "monocypher-ed25519.h"
#include "update_manifest.h"
#include "update_manifest_writer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned int failures;
static unsigned long checks;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

#define OK STARSTRUCK_KEY_LIST_OK
#define SIG STARSTRUCK_KEY_LIST_SIGNATURE_SIZE
#define MAXSZ STARSTRUCK_KEY_LIST_MAX_SIZE
#define DAY UINT64_C(86400)
#define T0 UINT64_C(1800000000)

struct keypair {
    uint8_t secret[64];
    struct starstruck_boot_key pub;
};

static struct keypair root, root2, rel_a, rel_b, rel_c, outsider;

static void make_key(struct keypair *k, uint8_t seed_byte)
{
    uint8_t seed[32];

    memset(seed, seed_byte, sizeof(seed));
    crypto_ed25519_key_pair(k->secret, k->pub.public_key, seed);
    starstruck_boot_key_id(k->pub.public_key, k->pub.key_id);
}

static void add_key(struct starstruck_key_list *l, const struct keypair *k,
                    uint32_t usage, uint64_t not_before, uint64_t not_after)
{
    struct starstruck_key_list_entry *e = &l->keys[l->key_count++];

    memset(e, 0, sizeof(*e));
    memcpy(e->public_key, k->pub.public_key, sizeof(e->public_key));
    e->usage = usage;
    e->not_before = not_before;
    e->not_after = not_after;
}

/* Sequence 1: key A signs everything for a year, key B signs updates only. */
static void base_list(struct starstruck_key_list *l, uint64_t sequence)
{
    memset(l, 0, sizeof(*l));
    l->sequence = sequence;
    l->issued_at = T0;
    l->expires_at = T0 + 90u * DAY;
    memcpy(l->root_key_id, root.pub.key_id, sizeof(l->root_key_id));
    add_key(l, &rel_a, STARSTRUCK_KEY_USE_KNOWN, T0 - DAY, T0 + 365u * DAY);
    add_key(l, &rel_b, STARSTRUCK_KEY_USE_UPDATE, T0 - DAY, T0 + 365u * DAY);
}

static size_t build(const struct starstruck_key_list *l, uint8_t *out, const uint8_t *secret)
{
    size_t size = starstruck_key_list_write(l, out, MAXSZ);

    if (size != 0u)
        crypto_ed25519_sign(out + size - SIG, secret, out, size - SIG);
    return size;
}

static void base_policy(struct starstruck_key_list_policy *p)
{
    memset(p, 0, sizeof(*p));
    p->roots = &root.pub;
    p->root_count = 1;
    p->check_time = 1;
    p->now = T0 + 3600u;
}

static int is_zero(const void *p, size_t size)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;

    for (i = 0; i < size; ++i)
        if (b[i] != 0u)
            return 0;
    return 1;
}

static enum starstruck_key_list_result verify_with(const struct starstruck_key_list *l,
                                                   const struct starstruck_key_list_policy *p)
{
    uint8_t bytes[MAXSZ];
    struct starstruck_key_list out;
    size_t size = build(l, bytes, root.secret);
    enum starstruck_key_list_result r;

    memset(&out, 0xA5, sizeof(out));
    r = starstruck_key_list_verify(bytes, size, p, &out);
    if (r != OK)
        CHECK(is_zero(&out, sizeof(out)));
    return r;
}

static void test_good(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    struct starstruck_key_list_policy p;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_list(&l, 1);
    base_policy(&p);
    size = build(&l, bytes, root.secret);
    CHECK(size == 64u + 2u * 64u + 64u);
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == OK);
    CHECK(out.sequence == 1u && out.key_count == 2u);
    CHECK(out.issued_at == T0 && out.expires_at == T0 + 90u * DAY);
    CHECK(memcmp(out.keys[0].key_id, rel_a.pub.key_id, 8) == 0);
    CHECK(memcmp(out.keys[1].public_key, rel_b.pub.public_key, 32) == 0);
    CHECK(out.keys[1].usage == STARSTRUCK_KEY_USE_UPDATE);
    CHECK(out.signed_size == size - SIG);

    /* The most keys allowed. */
    base_list(&l, 1);
    while (l.key_count < STARSTRUCK_KEY_LIST_MAX_KEYS) {
        struct keypair k;

        make_key(&k, (uint8_t)(0x80u + l.key_count));
        add_key(&l, &k, STARSTRUCK_KEY_USE_BOOT, 0, 1);
    }
    CHECK(verify_with(&l, &p) == OK);
    l.key_count = STARSTRUCK_KEY_LIST_MAX_KEYS + 1u;
    CHECK(starstruck_key_list_write(&l, bytes, sizeof(bytes)) == 0u);
}

static void test_arguments(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    struct starstruck_key_list_policy p;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_list(&l, 1);
    base_policy(&p);
    size = build(&l, bytes, root.secret);
    CHECK(starstruck_key_list_verify(bytes, size, &p, NULL) == STARSTRUCK_KEY_LIST_ERR_ARGUMENT);
    CHECK(starstruck_key_list_verify(bytes, size, NULL, &out) == STARSTRUCK_KEY_LIST_ERR_ARGUMENT);
    CHECK(starstruck_key_list_verify(NULL, size, &p, &out) == STARSTRUCK_KEY_LIST_ERR_ARGUMENT);
    CHECK(starstruck_key_list_parse(bytes, size, NULL) == STARSTRUCK_KEY_LIST_ERR_ARGUMENT);
    p.roots = NULL;
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == STARSTRUCK_KEY_LIST_ERR_ARGUMENT);
    p.root_count = 0;
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) ==
          STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT);
}

static enum starstruck_key_list_result edit_u8(size_t offset, uint8_t value)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_list(&l, 1);
    size = build(&l, bytes, root.secret);
    bytes[offset] = value;
    crypto_ed25519_sign(bytes + size - SIG, root.secret, bytes, size - SIG);
    return starstruck_key_list_parse(bytes, size, &out);
}

static void test_format(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list_policy p;
    size_t i;

    base_policy(&p);
    CHECK(edit_u8(0, 'X') == STARSTRUCK_KEY_LIST_ERR_MAGIC);
    CHECK(edit_u8(4, 2) == STARSTRUCK_KEY_LIST_ERR_VERSION);
    CHECK(edit_u8(6, 65) == STARSTRUCK_KEY_LIST_ERR_LAYOUT);
    CHECK(edit_u8(14, 65) == STARSTRUCK_KEY_LIST_ERR_LAYOUT);
    CHECK(edit_u8(9, 0) == STARSTRUCK_KEY_LIST_ERR_SIZE); /* total 256 -> 0 */
    CHECK(edit_u8(12, 3) == STARSTRUCK_KEY_LIST_ERR_SIZE);
    CHECK(edit_u8(12, 0) == STARSTRUCK_KEY_LIST_ERR_KEY_COUNT);
    CHECK(edit_u8(12, 17) == STARSTRUCK_KEY_LIST_ERR_KEY_COUNT);
    for (i = 48; i < 64; ++i)
        CHECK(edit_u8(i, 1) == STARSTRUCK_KEY_LIST_ERR_RESERVED);
    for (i = 64 + 52; i < 64 + 64; ++i)
        CHECK(edit_u8(i, 1) == STARSTRUCK_KEY_LIST_ERR_RESERVED);
    CHECK(edit_u8(64 + 48, 0) == STARSTRUCK_KEY_LIST_ERR_USAGE);
    CHECK(edit_u8(64 + 48, 8) == STARSTRUCK_KEY_LIST_ERR_USAGE);
    CHECK(edit_u8(64 + 51, 1) == STARSTRUCK_KEY_LIST_ERR_USAGE);

    base_list(&l, 0);
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_SEQUENCE_ZERO);
    base_list(&l, 1);
    l.expires_at = l.issued_at;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_TIMES);
    base_list(&l, 1);
    l.keys[1].not_after = l.keys[1].not_before;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_WINDOW);
    /* The same key twice. */
    base_list(&l, 1);
    add_key(&l, &rel_a, STARSTRUCK_KEY_USE_BOOT, 0, 1);
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_DUPLICATE);
    /* The root key may never sign releases. */
    base_list(&l, 1);
    add_key(&l, &root, STARSTRUCK_KEY_USE_BOOT, 0, 1);
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_ROOT_LISTED);
}

static void test_trust(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    struct starstruck_key_list_policy p;
    uint8_t bytes[MAXSZ];
    size_t size;
    size_t i;

    base_list(&l, 1);
    base_policy(&p);
    /* Signed by someone else, claiming to be the root. */
    size = build(&l, bytes, outsider.secret);
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == STARSTRUCK_KEY_LIST_ERR_SIGNATURE);
    /* Signed by a release key: release keys can't extend their own list. */
    size = build(&l, bytes, rel_a.secret);
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == STARSTRUCK_KEY_LIST_ERR_SIGNATURE);
    /* Naming a root that isn't pinned. */
    memcpy(l.root_key_id, outsider.pub.key_id, 8);
    size = build(&l, bytes, outsider.secret);
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) ==
          STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT);
    /* A second pinned root works (for rotation later). */
    {
        struct starstruck_boot_key roots[2];

        roots[0] = root.pub;
        roots[1] = root2.pub;
        p.roots = roots;
        p.root_count = 2;
        base_list(&l, 1);
        memcpy(l.root_key_id, root2.pub.key_id, 8);
        size = build(&l, bytes, root2.secret);
        CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == OK);
        /* A pinned entry whose id doesn't belong to its key is ignored. */
        roots[1].key_id[0] ^= 1u;
        CHECK(starstruck_key_list_verify(bytes, size, &p, &out) ==
              STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT);
        base_policy(&p);
    }
    /* Every single flipped bit after signing is refused. */
    base_list(&l, 1);
    size = build(&l, bytes, root.secret);
    for (i = 0; i < size * 8u; ++i) {
        bytes[i / 8u] ^= (uint8_t)(1u << (i % 8u));
        CHECK(starstruck_key_list_verify(bytes, size, &p, &out) != OK);
        bytes[i / 8u] ^= (uint8_t)(1u << (i % 8u));
    }
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == OK);
    CHECK(starstruck_key_list_verify(bytes, size - 1u, &p, &out) == STARSTRUCK_KEY_LIST_ERR_SIZE);
}

static void test_sequence_and_time(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list_policy p;

    base_list(&l, 5);
    base_policy(&p);
    p.minimum_sequence = 5;
    CHECK(verify_with(&l, &p) == OK);   /* the same list again */
    p.minimum_sequence = 6;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_OLDER);
    p.minimum_sequence = 4;
    CHECK(verify_with(&l, &p) == OK);

    base_policy(&p);
    p.now = 0;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_CLOCK_UNKNOWN);
    p.now = l.expires_at;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_EXPIRED);
    p.now = l.expires_at - 1u;
    CHECK(verify_with(&l, &p) == OK);
    p.now = T0 - DAY - 1u;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_NOT_YET_VALID);
    p.now = T0 - DAY;
    CHECK(verify_with(&l, &p) == OK);   /* one day of clock drift is fine */

    /* The loader ignores time: a wrong clock never stops a boot. */
    p.check_time = 0;
    p.now = 0;
    CHECK(verify_with(&l, &p) == OK);
    p.now = T0 + 9999u * DAY;
    CHECK(verify_with(&l, &p) == OK);
    /* But never the sequence. */
    p.minimum_sequence = 6;
    CHECK(verify_with(&l, &p) == STARSTRUCK_KEY_LIST_ERR_OLDER);
}

static void test_keys_for(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    struct starstruck_key_list_policy p;
    struct starstruck_boot_key keys[STARSTRUCK_KEY_LIST_MAX_KEYS];
    uint8_t bytes[MAXSZ];
    size_t size;
    size_t n;
    uint8_t id[8];

    base_list(&l, 1);
    add_key(&l, &rel_c, STARSTRUCK_KEY_USE_DEFINITIONS, T0 + 10u * DAY, T0 + 20u * DAY);
    base_policy(&p);
    size = build(&l, bytes, root.secret);
    CHECK(starstruck_key_list_verify(bytes, size, &p, &out) == OK);

    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_BOOT, 1, p.now, keys, 16);
    CHECK(n == 1u && memcmp(keys[0].public_key, rel_a.pub.public_key, 32) == 0);
    starstruck_boot_key_id(keys[0].public_key, id);
    CHECK(memcmp(keys[0].key_id, id, 8) == 0);
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_UPDATE, 1, p.now, keys, 16);
    CHECK(n == 2u);
    CHECK(memcmp(keys[1].public_key, rel_b.pub.public_key, 32) == 0);
    /* Key C's window has not started yet. */
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_DEFINITIONS, 1, p.now, keys, 16);
    CHECK(n == 1u && memcmp(keys[0].public_key, rel_a.pub.public_key, 32) == 0);
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_DEFINITIONS, 1, T0 + 10u * DAY,
                                     keys, 16);
    CHECK(n == 2u);
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_DEFINITIONS, 1, T0 + 20u * DAY,
                                     keys, 16);
    CHECK(n == 1u);
    /* Without time rules every key with the use is given. */
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_DEFINITIONS, 0, 0, keys, 16);
    CHECK(n == 2u);
    /* After every window ends, no key signs anything. */
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_UPDATE, 1, T0 + 365u * DAY,
                                     keys, 16);
    CHECK(n == 0u);
    /* Capacity, and bad requests. */
    n = starstruck_key_list_keys_for(&out, STARSTRUCK_KEY_USE_UPDATE, 1, p.now, keys, 1);
    CHECK(n == 1u);
    CHECK(starstruck_key_list_keys_for(&out, 0, 0, 0, keys, 16) == 0u);
    CHECK(starstruck_key_list_keys_for(&out, 3, 0, 0, keys, 16) == 0u);   /* two uses */
    CHECK(starstruck_key_list_keys_for(&out, 8, 0, 0, keys, 16) == 0u);
    CHECK(starstruck_key_list_keys_for(NULL, 1, 0, 0, keys, 16) == 0u);
    CHECK(starstruck_key_list_keys_for(&out, 1, 0, 0, NULL, 16) == 0u);
}

/* ---- With the real checkers -------------------------------------------- */

static size_t make_update(uint8_t *out, const struct keypair *signer, uint64_t release)
{
    static uint8_t kernel[100];
    uint8_t bm[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
    struct starstruck_boot_manifest b;
    struct starstruck_update_manifest m;
    size_t bm_size;
    size_t size;

    memset(&b, 0, sizeof(b));
    b.version = STARSTRUCK_BOOT_MANIFEST_VERSION;
    b.security_version = 5;
    b.release_id = release;
    memcpy(b.key_id, signer->pub.key_id, 8);
    b.entry_count = 1;
    b.entries[0].role = STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL;
    b.entries[0].image_size = sizeof(kernel);
    starstruck_boot_hash_image(kernel, sizeof(kernel), b.entries[0].sha512);
    memcpy(b.entries[0].path, "\\EFI\\STARSTRUCK\\kernel.elf", 26);
    bm_size = starstruck_boot_manifest_write(&b, bm, sizeof(bm));
    crypto_ed25519_sign(bm + bm_size - 64, signer->secret, bm, bm_size - 64);

    memset(&m, 0, sizeof(m));
    memcpy(m.key_id, signer->pub.key_id, 8);
    m.security_version = 5;
    m.release_id = release;
    m.minimum_from_release = 1;
    m.slot_layout_version = 1;
    m.issued_at = T0;
    m.expires_at = T0 + 30u * DAY;
    m.entry_count = 2;
    m.entries[0].role = STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST;
    m.entries[0].file_size = bm_size;
    starstruck_boot_hash_image(bm, bm_size, m.entries[0].sha512);
    memcpy(m.entries[0].name, "boot.manifest", 13);
    m.entries[1].role = STARSTRUCK_UPDATE_FILE_KERNEL;
    m.entries[1].file_size = sizeof(kernel);
    starstruck_boot_hash_image(kernel, sizeof(kernel), m.entries[1].sha512);
    memcpy(m.entries[1].name, "kernel.elf", 10);
    size = starstruck_update_manifest_write(&m, out, STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE);
    crypto_ed25519_sign(out + size - 64, signer->secret, out, size - 64);
    return size;
}

static enum starstruck_update_manifest_result check_update(
    const struct starstruck_key_list *list, const uint8_t *update, size_t size)
{
    struct starstruck_boot_key keys[STARSTRUCK_KEY_LIST_MAX_KEYS];
    struct starstruck_update_context c;
    struct starstruck_update_manifest out;

    memset(&c, 0, sizeof(c));
    c.key_count = starstruck_key_list_keys_for(list, STARSTRUCK_KEY_USE_UPDATE, 1,
                                               T0 + 3600u, keys, 16);
    c.keys = keys;
    c.installed_release_id = 10;
    c.slot_layout_version = 1;
    c.now = T0 + 3600u;
    return starstruck_update_manifest_verify(update, size, &c, &out);
}

static void test_revocation_end_to_end(void)
{
    struct starstruck_key_list l1;
    struct starstruck_key_list l2;
    struct starstruck_key_list got;
    struct starstruck_key_list_policy p;
    uint8_t list1[MAXSZ];
    uint8_t list2[MAXSZ];
    uint8_t update_b[STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE];
    uint8_t update_a[STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE];
    uint8_t update_x[STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE];
    size_t s1, s2, ub, ua, ux;

    base_policy(&p);
    base_list(&l1, 1);
    s1 = build(&l1, list1, root.secret);
    ub = make_update(update_b, &rel_b, 20);
    ua = make_update(update_a, &rel_a, 20);
    ux = make_update(update_x, &outsider, 20);

    /* List 1: key B may sign updates. */
    CHECK(starstruck_key_list_verify(list1, s1, &p, &got) == OK);
    CHECK(check_update(&got, update_b, ub) == STARSTRUCK_UPDATE_MANIFEST_OK);
    CHECK(check_update(&got, update_a, ua) == STARSTRUCK_UPDATE_MANIFEST_OK);
    CHECK(check_update(&got, update_x, ux) == STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY);

    /* Key B leaks. The root signs list 2 without it. */
    base_list(&l2, 2);
    l2.key_count = 1;
    s2 = build(&l2, list2, root.secret);
    CHECK(starstruck_key_list_verify(list2, s2, &p, &got) == OK);
    CHECK(check_update(&got, update_b, ub) == STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY);
    CHECK(check_update(&got, update_a, ua) == STARSTRUCK_UPDATE_MANIFEST_OK);

    /* The machine now stores sequence 2; list 1 can't be brought back. */
    p.minimum_sequence = 2;
    CHECK(starstruck_key_list_verify(list1, s1, &p, &got) == STARSTRUCK_KEY_LIST_ERR_OLDER);
    p.check_time = 0;   /* not at boot either */
    CHECK(starstruck_key_list_verify(list1, s1, &p, &got) == STARSTRUCK_KEY_LIST_ERR_OLDER);

    /* Boot manifests: only keys with the boot use, no time rule at boot. */
    {
        struct starstruck_boot_key keys[STARSTRUCK_KEY_LIST_MAX_KEYS];
        size_t n;

        CHECK(starstruck_key_list_verify(list1, s1, &(struct starstruck_key_list_policy){
                  &root.pub, 1, 1, 0, 0}, &got) == OK);
        n = starstruck_key_list_keys_for(&got, STARSTRUCK_KEY_USE_BOOT, 0, 0, keys, 16);
        CHECK(n == 1u && memcmp(keys[0].key_id, rel_a.pub.key_id, 8) == 0);
        CHECK(starstruck_boot_find_key(keys, n, rel_b.pub.key_id) == NULL);
    }
}

static void test_random(void)
{
    struct starstruck_key_list l;
    struct starstruck_key_list out;
    struct starstruck_key_list_policy p;
    uint8_t good[MAXSZ];
    uint8_t bytes[MAXSZ];
    size_t size;
    unsigned int round;

    base_list(&l, 1);
    base_policy(&p);
    size = build(&l, good, root.secret);
    srand(4242u);
    for (round = 0; round < 20000u; ++round) {
        size_t n = (size_t)rand() % (MAXSZ + 1u);
        size_t i;

        memcpy(bytes, good, size);
        if (round % 2u == 0u) {
            unsigned int edits = 1u + (unsigned int)rand() % 6u;

            for (i = 0; i < edits; ++i)
                bytes[(size_t)rand() % size] = (uint8_t)rand();
            n = size;
        } else {
            for (i = 16; i < n; ++i)
                bytes[i] = (uint8_t)rand();
        }
        if (starstruck_key_list_verify(bytes, n, &p, &out) == OK)
            CHECK(n == size && memcmp(bytes, good, size) == 0);
        (void)starstruck_key_list_parse(bytes, n, &out);
    }
}

int main(void)
{
    make_key(&root, 0x01);
    make_key(&root2, 0x02);
    make_key(&rel_a, 0x0A);
    make_key(&rel_b, 0x0B);
    make_key(&rel_c, 0x0C);
    make_key(&outsider, 0x66);

    test_good();
    test_arguments();
    test_format();
    test_trust();
    test_sequence_and_time();
    test_keys_for();
    test_revocation_end_to_end();
    test_random();

    if (failures != 0u) {
        (void)fprintf(stderr, "key list tests: %u of %lu checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("key list tests passed (%lu checks)\n", checks);
    return 0;
}
