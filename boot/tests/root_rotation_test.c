/*
 * Tests for root key rotation (boot/state/root_rotation.c).
 * Throwaway keys from fixed seeds only.
 */
#include "boot_verify.h"
#include "key_list.h"
#include "key_list_writer.h"
#include "monocypher-ed25519.h"
#include "root_rotation.h"
#include "root_rotation_writer.h"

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

#define OK STARSTRUCK_ROOT_ROTATION_OK
#define SZ STARSTRUCK_ROOT_ROTATION_SIZE
#define T0 UINT64_C(1800000000)

struct keypair {
    uint8_t secret[64];
    struct starstruck_boot_key pub;
};

static struct keypair r1, r2, r3, thief, rel;

static void make_key(struct keypair *k, uint8_t seed_byte)
{
    uint8_t seed[32];

    memset(seed, seed_byte, sizeof(seed));
    crypto_ed25519_key_pair(k->secret, k->pub.public_key, seed);
    starstruck_boot_key_id(k->pub.public_key, k->pub.key_id);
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

static enum starstruck_root_rotation_result check(const uint8_t *rec,
                                                  const struct starstruck_boot_key *current,
                                                  uint64_t stored)
{
    struct starstruck_root_rotation out;
    enum starstruck_root_rotation_result r;

    memset(&out, 0xA5, sizeof(out));
    r = starstruck_root_rotation_verify(rec, SZ, current, stored, &out);
    if (r != OK)
        CHECK(is_zero(&out, sizeof(out)));
    return r;
}

/* Re-signs bytes 0..79 with both keys after an edit. */
static void resign(uint8_t *rec, const struct keypair *old_k, const struct keypair *new_k)
{
    crypto_ed25519_sign(rec + 80, old_k->secret, rec, 80);
    crypto_ed25519_sign(rec + 144, new_k->secret, rec, 80);
}

static void test_good_and_chain(void)
{
    uint8_t a[SZ];
    uint8_t b[SZ];
    struct starstruck_root_rotation out;
    struct starstruck_boot_key current = r1.pub;
    uint64_t number = 0;

    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, a);
    starstruck_root_rotation_write(2, T0 + 1000, r2.secret, r3.secret, b);
    CHECK(starstruck_root_rotation_verify(a, SZ, &current, number, &out) == OK);
    CHECK(out.number == 1u && out.issued_at == T0);
    CHECK(memcmp(out.old_root_key_id, r1.pub.key_id, 8) == 0);
    CHECK(memcmp(out.new_root.public_key, r2.pub.public_key, 32) == 0);
    CHECK(memcmp(out.new_root.key_id, r2.pub.key_id, 8) == 0);

    /* A machine two rotations behind applies them in order... */
    CHECK(check(b, &current, number) == STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT);
    current = out.new_root;
    number = out.number;
    CHECK(starstruck_root_rotation_verify(b, SZ, &current, number, &out) == OK);
    current = out.new_root;
    number = out.number;
    CHECK(memcmp(current.public_key, r3.pub.public_key, 32) == 0 && number == 2u);
    /* ...and can't go back to an earlier root. */
    CHECK(check(a, &current, number) == STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT);
    CHECK(check(a, &r1.pub, number) == STARSTRUCK_ROOT_ROTATION_ERR_OLDER);
    CHECK(check(b, &r2.pub, number) == STARSTRUCK_ROOT_ROTATION_ERR_OLDER);
}

static void test_signatures(void)
{
    uint8_t rec[SZ];
    size_t i;

    /* Signed by the old root only: the new key's holder didn't agree. */
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    memset(rec + 144, 0, 64);
    crypto_ed25519_sign(rec + 144, thief.secret, rec, 80);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_NEW_SIGNATURE);
    /* A thief without the old root names their own key. */
    starstruck_root_rotation_write(1, T0, thief.secret, thief.secret, rec);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_SAME_KEY);
    {
        struct keypair fake_old = thief;
        uint8_t t[SZ];

        /* Claims to come from r1, but r1 never signed it. */
        starstruck_root_rotation_write(1, T0, fake_old.secret, r3.secret, t);
        memcpy(t + 24, r1.pub.key_id, 8);
        resign(t, &thief, &r3);
        CHECK(check(t, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_OLD_SIGNATURE);
    }
    /* A release key can't take over as root. */
    starstruck_root_rotation_write(1, T0, rel.secret, r2.secret, rec);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT);
    /* Signatures swapped. */
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    {
        uint8_t tmp[64];

        memcpy(tmp, rec + 80, 64);
        memcpy(rec + 80, rec + 144, 64);
        memcpy(rec + 144, tmp, 64);
    }
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_OLD_SIGNATURE);
    /* Every single flipped bit is refused. */
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    for (i = 0; i < SZ * 8u; ++i) {
        struct starstruck_root_rotation out;

        rec[i / 8u] ^= (uint8_t)(1u << (i % 8u));
        if (i / 8u >= 16u && i / 8u < 24u) {
            /* issued_at is informational, but still signed. */
            CHECK(starstruck_root_rotation_verify(rec, SZ, &r1.pub, 0, &out) != OK);
        } else {
            CHECK(starstruck_root_rotation_verify(rec, SZ, &r1.pub, 0, &out) != OK);
        }
        rec[i / 8u] ^= (uint8_t)(1u << (i % 8u));
    }
    CHECK(check(rec, &r1.pub, 0) == OK);
}

static void test_format(void)
{
    uint8_t rec[SZ];
    struct starstruck_root_rotation out;
    struct starstruck_boot_key bad;
    size_t i;

    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    CHECK(starstruck_root_rotation_verify(rec, SZ - 1u, &r1.pub, 0, &out) ==
          STARSTRUCK_ROOT_ROTATION_ERR_SIZE);
    CHECK(starstruck_root_rotation_verify(rec, SZ + 1u, &r1.pub, 0, &out) ==
          STARSTRUCK_ROOT_ROTATION_ERR_SIZE);
    CHECK(starstruck_root_rotation_verify(NULL, SZ, &r1.pub, 0, &out) ==
          STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT);
    CHECK(starstruck_root_rotation_verify(rec, SZ, NULL, 0, &out) ==
          STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT);
    CHECK(starstruck_root_rotation_verify(rec, SZ, &r1.pub, 0, NULL) ==
          STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT);
    CHECK(starstruck_root_rotation_parse(rec, SZ, NULL) == STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT);

    rec[0] = 'X';
    resign(rec, &r1, &r2);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_MAGIC);
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    rec[4] = 2;
    resign(rec, &r1, &r2);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_VERSION);
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    rec[6] = 0;
    resign(rec, &r1, &r2);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_SIZE);
    for (i = 64; i < 80; ++i) {
        starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
        rec[i] = 1;
        resign(rec, &r1, &r2);
        CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_RESERVED);
    }
    starstruck_root_rotation_write(0, T0, r1.secret, r2.secret, rec);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_NUMBER_ZERO);
    starstruck_root_rotation_write(1, T0, r1.secret, r1.secret, rec);
    CHECK(check(rec, &r1.pub, 0) == STARSTRUCK_ROOT_ROTATION_ERR_SAME_KEY);
    /* A pinned root whose id doesn't belong to its key matches nothing. */
    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    bad = r1.pub;
    bad.public_key[0] ^= 1u;
    memcpy(bad.key_id, r1.pub.key_id, 8);
    CHECK(check(rec, &bad, 0) == STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT);
    /* The number only goes up; the clock is never consulted. */
    starstruck_root_rotation_write(5, 1, r1.secret, r2.secret, rec);
    CHECK(check(rec, &r1.pub, 4) == OK);
    CHECK(check(rec, &r1.pub, 5) == STARSTRUCK_ROOT_ROTATION_ERR_OLDER);
    CHECK(check(rec, &r1.pub, UINT64_MAX) == STARSTRUCK_ROOT_ROTATION_ERR_OLDER);
}

/* After a rotation, key lists signed by the new root are accepted and lists
 * signed by the old root are not. */
static void test_with_key_lists(void)
{
    uint8_t rec[SZ];
    struct starstruck_root_rotation rot;
    struct starstruck_key_list l;
    struct starstruck_key_list got;
    struct starstruck_key_list_policy p;
    uint8_t old_list[STARSTRUCK_KEY_LIST_MAX_SIZE];
    uint8_t new_list[STARSTRUCK_KEY_LIST_MAX_SIZE];
    size_t so, sn;

    memset(&l, 0, sizeof(l));
    l.sequence = 7;
    l.issued_at = T0;
    l.expires_at = T0 + 1000;
    l.key_count = 1;
    memcpy(l.keys[0].public_key, rel.pub.public_key, 32);
    l.keys[0].usage = STARSTRUCK_KEY_USE_UPDATE;
    l.keys[0].not_after = 1;
    memcpy(l.root_key_id, r1.pub.key_id, 8);
    so = starstruck_key_list_write(&l, old_list, sizeof(old_list));
    crypto_ed25519_sign(old_list + so - 64, r1.secret, old_list, so - 64);
    l.sequence = 8;
    memcpy(l.root_key_id, r2.pub.key_id, 8);
    sn = starstruck_key_list_write(&l, new_list, sizeof(new_list));
    crypto_ed25519_sign(new_list + sn - 64, r2.secret, new_list, sn - 64);

    memset(&p, 0, sizeof(p));
    p.roots = &r1.pub;
    p.root_count = 1;
    CHECK(starstruck_key_list_verify(old_list, so, &p, &got) == STARSTRUCK_KEY_LIST_OK);
    CHECK(starstruck_key_list_verify(new_list, sn, &p, &got) == STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT);

    starstruck_root_rotation_write(1, T0, r1.secret, r2.secret, rec);
    CHECK(starstruck_root_rotation_verify(rec, SZ, &r1.pub, 0, &rot) == OK);
    p.roots = &rot.new_root;
    CHECK(starstruck_key_list_verify(new_list, sn, &p, &got) == STARSTRUCK_KEY_LIST_OK);
    CHECK(starstruck_key_list_verify(old_list, so, &p, &got) == STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT);
}

static void test_random(void)
{
    uint8_t good[SZ];
    uint8_t bytes[SZ];
    unsigned int round;

    starstruck_root_rotation_write(3, T0, r1.secret, r2.secret, good);
    srand(777u);
    for (round = 0; round < 20000u; ++round) {
        struct starstruck_root_rotation out;
        unsigned int edits = 1u + (unsigned int)rand() % 8u;
        unsigned int i;

        memcpy(bytes, good, SZ);
        for (i = 0; i < edits; ++i)
            bytes[(size_t)rand() % SZ] = (uint8_t)rand();
        if (starstruck_root_rotation_verify(bytes, SZ, &r1.pub, 2, &out) == OK)
            CHECK(memcmp(bytes, good, SZ) == 0);
    }
}

int main(void)
{
    make_key(&r1, 0x21);
    make_key(&r2, 0x22);
    make_key(&r3, 0x23);
    make_key(&thief, 0x66);
    make_key(&rel, 0x0A);

    test_good_and_chain();
    test_signatures();
    test_format();
    test_with_key_lists();
    test_random();

    if (failures != 0u) {
        (void)fprintf(stderr, "root rotation tests: %u of %lu checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("root rotation tests passed (%lu checks)\n", checks);
    return 0;
}
