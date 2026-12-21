/*
 * Tests for the signed update manifest (boot/state/update_manifest.c).
 * Uses throwaway keys made from fixed seeds; no real signing key exists in
 * the repository.
 */
#include "boot_manifest_writer.h"
#include "boot_verify.h"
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

#define SIG STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE
#define MAXSZ STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE

#define OK STARSTRUCK_UPDATE_MANIFEST_OK

static uint8_t trusted_secret[64];
static uint8_t other_secret[64];
static struct starstruck_boot_key trusted;
static struct starstruck_boot_key other;

static uint8_t kernel[4096];
static uint8_t initrd[1500];
static uint8_t system_image[9000];
static uint8_t boot_manifest[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
static size_t boot_manifest_size;

#define ISSUED UINT64_C(1800000000)
#define EXPIRES (ISSUED + UINT64_C(30) * 86400u)

static void make_key(struct starstruck_boot_key *key, uint8_t secret[64], uint8_t seed_byte)
{
    uint8_t seed[32];

    memset(seed, seed_byte, sizeof(seed));
    crypto_ed25519_key_pair(secret, key->public_key, seed);
    starstruck_boot_key_id(key->public_key, key->key_id);
}

static size_t make_boot_manifest(uint8_t *out, const uint8_t *secret,
                                 const struct starstruck_boot_key *key,
                                 uint32_t svn, uint64_t release)
{
    struct starstruck_boot_manifest m;
    static const char path[] = "\\EFI\\STARSTRUCK\\kernel.elf";
    size_t size;

    memset(&m, 0, sizeof(m));
    m.version = STARSTRUCK_BOOT_MANIFEST_VERSION;
    memcpy(m.key_id, key->key_id, sizeof(m.key_id));
    m.security_version = svn;
    m.release_id = release;
    m.entry_count = 1;
    m.entries[0].role = STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL;
    m.entries[0].image_size = sizeof(kernel);
    starstruck_boot_hash_image(kernel, sizeof(kernel), m.entries[0].sha512);
    memcpy(m.entries[0].path, path, strlen(path));
    size = starstruck_boot_manifest_write(&m, out, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE);
    crypto_ed25519_sign(out + size - 64, secret, out, size - 64);
    return size;
}

static void set_entry(struct starstruck_update_manifest_entry *e, uint32_t role,
                      const char *name, const void *data, size_t size)
{
    memset(e, 0, sizeof(*e));
    e->role = role;
    e->file_size = size;
    starstruck_boot_hash_image(data, size, e->sha512);
    memcpy(e->name, name, strlen(name));
}

static void base_manifest(struct starstruck_update_manifest *m)
{
    memset(m, 0, sizeof(*m));
    memcpy(m->key_id, trusted.key_id, sizeof(m->key_id));
    m->security_version = 5;
    m->slot_layout_version = 1;
    m->release_id = 100;
    m->minimum_from_release = 90;
    m->issued_at = ISSUED;
    m->expires_at = EXPIRES;
    m->entry_count = 4;
    set_entry(&m->entries[0], STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST, "boot.manifest",
              boot_manifest, boot_manifest_size);
    set_entry(&m->entries[1], STARSTRUCK_UPDATE_FILE_KERNEL, "kernel.elf",
              kernel, sizeof(kernel));
    set_entry(&m->entries[2], STARSTRUCK_UPDATE_FILE_INITRD, "initrd.img",
              initrd, sizeof(initrd));
    set_entry(&m->entries[3], STARSTRUCK_UPDATE_FILE_SYSTEM, "system-1_0.img",
              system_image, sizeof(system_image));
}

static void sign(uint8_t *out, size_t size, const uint8_t *secret)
{
    crypto_ed25519_sign(out + size - SIG, secret, out, size - SIG);
}

static size_t build(const struct starstruck_update_manifest *m, uint8_t *out,
                    const uint8_t *secret)
{
    size_t size = starstruck_update_manifest_write(m, out, MAXSZ);

    if (size != 0u)
        sign(out, size, secret);
    return size;
}

static void base_context(struct starstruck_update_context *c)
{
    memset(c, 0, sizeof(*c));
    c->keys = &trusted;
    c->key_count = 1;
    c->minimum_svn = 4;
    c->installed_release_id = 95;
    c->slot_layout_version = 1;
    c->now = ISSUED + 3600u;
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

static enum starstruck_update_manifest_result verify_with(
    const struct starstruck_update_manifest *m, const struct starstruck_update_context *c)
{
    uint8_t bytes[MAXSZ];
    struct starstruck_update_manifest out;
    size_t size = build(m, bytes, trusted_secret);
    enum starstruck_update_manifest_result r;

    memset(&out, 0xA5, sizeof(out));
    r = starstruck_update_manifest_verify(bytes, size, c, &out);
    if (r != STARSTRUCK_UPDATE_MANIFEST_OK)
        CHECK(is_zero(&out, sizeof(out)));
    return r;
}

static void test_good(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(size == 80u + 4u * 160u + 64u);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(out.security_version == 5u);
    CHECK(out.release_id == 100u);
    CHECK(out.minimum_from_release == 90u);
    CHECK(out.issued_at == ISSUED && out.expires_at == EXPIRES);
    CHECK(out.slot_layout_version == 1u);
    CHECK(out.entry_count == 4u);
    CHECK(out.signed_size == size - SIG);
    CHECK(strcmp(out.entries[3].name, "system-1_0.img") == 0);
    CHECK(memcmp(out.key_id, trusted.key_id, 8) == 0);

    /* Only the two required files. */
    m.entry_count = 2;
    CHECK(verify_with(&m, &c) == OK);
    /* Eight files, the most allowed. */
    base_manifest(&m);
    m.entry_count = 8;
    set_entry(&m.entries[4], STARSTRUCK_UPDATE_FILE_SYSTEM, "a", "x", 1);
    set_entry(&m.entries[5], STARSTRUCK_UPDATE_FILE_SYSTEM, "b", "x", 1);
    set_entry(&m.entries[6], STARSTRUCK_UPDATE_FILE_SYSTEM, "c", "x", 1);
    set_entry(&m.entries[7], STARSTRUCK_UPDATE_FILE_SYSTEM,
              "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdefg",
              "x", 1);
    CHECK(verify_with(&m, &c) == OK);
}

static void test_arguments(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    CHECK(starstruck_update_manifest_verify(bytes, size, NULL, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    CHECK(starstruck_update_manifest_verify(NULL, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    c.keys = NULL;
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    c.key_count = 0;
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY);
    CHECK(starstruck_update_manifest_parse(bytes, size, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    CHECK(starstruck_update_manifest_find(NULL, 1) == NULL);
    CHECK(starstruck_update_manifest_check_file(NULL, 1, bytes) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
}

static void test_sizes(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    uint8_t bytes[MAXSZ + 16];
    size_t size;
    size_t s;

    base_manifest(&m);
    size = build(&m, bytes, trusted_secret);
    for (s = 0; s <= sizeof(bytes); ++s) {
        enum starstruck_update_manifest_result r =
            starstruck_update_manifest_parse(bytes, s, &out);
        if (s == size)
            CHECK(r == OK);
        else
            CHECK(r != OK);
    }
}

/* Changing any single bit anywhere must make the full check fail. */
static void test_every_bit(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    size_t size;
    size_t i;
    unsigned int bit;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, bytes, trusted_secret);
    for (i = 0; i < size; ++i) {
        for (bit = 0; bit < 8u; ++bit) {
            bytes[i] ^= (uint8_t)(1u << bit);
            CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) != OK);
            bytes[i] ^= (uint8_t)(1u << bit);
        }
    }
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
}

static void test_keys(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    struct starstruck_boot_key table[2];
    uint8_t bytes[MAXSZ];
    size_t size;

    base_context(&c);
    base_manifest(&m);
    memcpy(m.key_id, other.key_id, 8);
    size = build(&m, bytes, other_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY);

    /* Names the trusted key but was signed by another one. */
    base_manifest(&m);
    size = build(&m, bytes, other_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_SIGNATURE);

    /* A table entry whose id does not belong to its key is ignored. */
    table[0] = other;
    memcpy(table[0].key_id, trusted.key_id, 8);
    c.keys = table;
    c.key_count = 1;
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY);
    /* With the real key later in the table it is found. */
    table[1] = trusted;
    c.key_count = 2;
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    /* A boot manifest is not an update manifest, even when validly signed. */
    CHECK(starstruck_update_manifest_verify(boot_manifest, boot_manifest_size, &c, &out) !=
          OK);
}

static void test_clock(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_context c;

    base_manifest(&m);
    base_context(&c);
    c.now = 0;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_CLOCK_UNKNOWN);
    c.now = EXPIRES;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED);
    c.now = EXPIRES + 1000000u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED);
    c.now = EXPIRES - 1u;
    CHECK(verify_with(&m, &c) == OK);
    c.now = ISSUED - 86400u;
    CHECK(verify_with(&m, &c) == OK);
    c.now = ISSUED - 86401u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_YET_VALID);
    c.now = 1;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_YET_VALID);

    /* Offline install from a USB stick on a machine with no clock. */
    c.allow_stale = 1;
    c.now = 0;
    CHECK(verify_with(&m, &c) == OK);
    c.now = EXPIRES + 1000000u;
    CHECK(verify_with(&m, &c) == OK);
    /* allow_stale never skips the rollback rules. */
    c.minimum_svn = 6;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLLBACK);

    base_context(&c);
    m.expires_at = m.issued_at;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_TIMES);
    m.expires_at = m.issued_at - 1u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_TIMES);
}

static void test_version_rules(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_context c;

    base_manifest(&m);
    base_context(&c);
    c.minimum_svn = 5;
    CHECK(verify_with(&m, &c) == OK);
    c.minimum_svn = 6;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLLBACK);

    base_context(&c);
    c.installed_release_id = 99;
    CHECK(verify_with(&m, &c) == OK);
    c.installed_release_id = 100;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER);
    c.installed_release_id = 150;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER);

    c.installed_release_id = 90;
    CHECK(verify_with(&m, &c) == OK);
    c.installed_release_id = 89;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_UPGRADE_PATH);

    base_context(&c);
    m.slot_layout_version = 2;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_SLOT_LAYOUT);
    c.slot_layout_version = 2;
    CHECK(verify_with(&m, &c) == OK);
    m.slot_layout_version = 0;
    CHECK(verify_with(&m, &c) == OK);
}

/* Edits raw bytes, signs again, and returns the parse result. */
static enum starstruck_update_manifest_result edit_u8(size_t offset, uint8_t value)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    uint8_t bytes[MAXSZ];
    size_t size;

    base_manifest(&m);
    size = build(&m, bytes, trusted_secret);
    bytes[offset] = value;
    sign(bytes, size, trusted_secret);
    return starstruck_update_manifest_parse(bytes, size, &out);
}

static void test_format(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_context c;
    size_t i;

    base_context(&c);
    CHECK(edit_u8(0, 'X') == STARSTRUCK_UPDATE_MANIFEST_ERR_MAGIC);
    CHECK(edit_u8(4, 2) == STARSTRUCK_UPDATE_MANIFEST_ERR_VERSION);
    CHECK(edit_u8(6, 81) == STARSTRUCK_UPDATE_MANIFEST_ERR_LAYOUT);
    CHECK(edit_u8(14, 161) == STARSTRUCK_UPDATE_MANIFEST_ERR_LAYOUT);
    CHECK(edit_u8(8, 0) == STARSTRUCK_UPDATE_MANIFEST_ERR_SIZE);
    CHECK(edit_u8(12, 3) == STARSTRUCK_UPDATE_MANIFEST_ERR_SIZE);
    CHECK(edit_u8(16, 1) == STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED);
    CHECK(edit_u8(19, 0x80) == STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED);
    /* Bundle kind: 1 (definitions) needs exactly one entry; others unknown. */
    CHECK(edit_u8(66, 1) == STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT);
    CHECK(edit_u8(66, 2) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);
    CHECK(edit_u8(67, 1) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);
    for (i = 68; i < 80; ++i)
        CHECK(edit_u8(i, 1) == STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED);
    /* Entry flags. */
    CHECK(edit_u8(80 + 4, 1) == STARSTRUCK_UPDATE_MANIFEST_ERR_RESERVED);
    /* Byte after a name's NUL. */
    CHECK(edit_u8(80 + 80 + 79, 'x') == STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    /* Name filling the whole field, so no NUL. */
    {
        struct starstruck_update_manifest out;
        uint8_t bytes[MAXSZ];
        size_t size;

        base_manifest(&m);
        size = build(&m, bytes, trusted_secret);
        memset(bytes + 80 + 80, 'a', 80);
        CHECK(starstruck_update_manifest_parse(bytes, size, &out) ==
              STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    }

    base_manifest(&m);
    m.entry_count = 1;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT);

    base_manifest(&m);
    m.entries[2].role = 0;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    m.entries[2].role = 6;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    /* Role 5 must be named wraith.defs. */
    m.entries[2].role = STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    m.entries[2].role = STARSTRUCK_UPDATE_FILE_KERNEL;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    m.entries[2].role = STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST;
    /* Too big to be a boot manifest: the size rule is checked first. */
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
    m.entries[2].file_size = 100;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    m.entries[2].role = STARSTRUCK_UPDATE_FILE_INITRD;
    m.entries[3].role = STARSTRUCK_UPDATE_FILE_INITRD;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);

    base_manifest(&m);
    m.entries[1].role = STARSTRUCK_UPDATE_FILE_SYSTEM;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE);
    base_manifest(&m);
    m.entries[0].role = STARSTRUCK_UPDATE_FILE_SYSTEM;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE);

    base_manifest(&m);
    m.entries[3].file_size = 0;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
    m.entries[3].file_size = STARSTRUCK_UPDATE_MANIFEST_MAX_FILE_SIZE;
    CHECK(verify_with(&m, &c) == OK);
    m.entries[3].file_size = STARSTRUCK_UPDATE_MANIFEST_MAX_FILE_SIZE + 1u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
    m.entries[3].file_size = UINT64_MAX;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
    base_manifest(&m);
    m.entries[0].file_size = STARSTRUCK_BOOT_MANIFEST_MAX_SIZE;
    CHECK(verify_with(&m, &c) == OK);
    m.entries[0].file_size = STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 1u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
}

static void test_names(void)
{
    static const char *const bad[] = {
        "", ".", "..", ".hidden", "a/b", "a\\b", "Kernel.elf", "a b", "a:b",
        "caf\xc3\xa9", "a\x01", "a\x7f",
    };
    static const char *const good[] = {
        "a", "0", "a.b", "a..b", "kernel-6.elf", "x_y", "a.",
    };
    struct starstruck_update_manifest m;
    struct starstruck_update_context c;
    size_t i;

    base_context(&c);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        base_manifest(&m);
        memset(m.entries[3].name, 0, sizeof(m.entries[3].name));
        memcpy(m.entries[3].name, bad[i], strlen(bad[i]));
        CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    }
    for (i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
        base_manifest(&m);
        memset(m.entries[3].name, 0, sizeof(m.entries[3].name));
        memcpy(m.entries[3].name, good[i], strlen(good[i]));
        CHECK(verify_with(&m, &c) == OK);
    }
    base_manifest(&m);
    memcpy(m.entries[3].name, "kernel.elf", sizeof("kernel.elf"));
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_DUPLICATE_NAME);
}

static void test_files(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    const struct starstruck_update_manifest_entry *e;
    uint8_t bytes[MAXSZ];
    uint8_t copy[sizeof(system_image) + 1];
    uint8_t hash[64];
    size_t size;
    size_t i;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);

    e = starstruck_update_manifest_find(&out, STARSTRUCK_UPDATE_FILE_KERNEL);
    CHECK(e != NULL && strcmp(e->name, "kernel.elf") == 0);
    CHECK(starstruck_update_manifest_check_file_data(e, kernel, sizeof(kernel)) == OK);
    CHECK(starstruck_update_manifest_check_file_data(e, kernel, sizeof(kernel) - 1u) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
    CHECK(starstruck_update_manifest_check_file_data(e, initrd, sizeof(initrd)) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
    starstruck_boot_hash_image(kernel, sizeof(kernel), hash);
    CHECK(starstruck_update_manifest_check_file(e, sizeof(kernel), hash) == OK);
    CHECK(starstruck_update_manifest_check_file(e, sizeof(kernel) + 1u, hash) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
    hash[63] ^= 1u;
    CHECK(starstruck_update_manifest_check_file(e, sizeof(kernel), hash) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);

    e = starstruck_update_manifest_find(&out, STARSTRUCK_UPDATE_FILE_SYSTEM);
    CHECK(e != NULL);
    memcpy(copy, system_image, sizeof(system_image));
    CHECK(starstruck_update_manifest_check_file_data(e, copy, sizeof(system_image)) == OK);
    /* Every byte position matters (sampled to keep the test quick). */
    for (i = 0; i < sizeof(system_image); i += 97u) {
        copy[i] ^= 0x10u;
        CHECK(starstruck_update_manifest_check_file_data(e, copy, sizeof(system_image)) ==
              STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
        copy[i] ^= 0x10u;
    }
    copy[sizeof(system_image)] = 0;
    CHECK(starstruck_update_manifest_check_file_data(e, copy, sizeof(copy)) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);

    CHECK(starstruck_update_manifest_find(&out, 99) == NULL);
    out.entry_count = 2;
    CHECK(starstruck_update_manifest_find(&out, STARSTRUCK_UPDATE_FILE_INITRD) == NULL);
}

static void test_boot_manifest(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    uint8_t bm[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
    size_t bm_size;
    size_t size;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(starstruck_update_manifest_check_boot_manifest(&out, boot_manifest,
                                                         boot_manifest_size, &c) == OK);
    CHECK(starstruck_update_manifest_check_boot_manifest(NULL, boot_manifest,
                                                         boot_manifest_size, &c) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);

    /* A changed boot manifest no longer matches its listed hash. */
    memcpy(bm, boot_manifest, boot_manifest_size);
    bm[30] ^= 1u;
    CHECK(starstruck_update_manifest_check_boot_manifest(&out, bm, boot_manifest_size, &c) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);

    /* Each case: a validly listed boot manifest that disagrees with the update. */
    {
        struct {
            const uint8_t *secret;
            const struct starstruck_boot_key *key;
            uint32_t svn;
            uint64_t release;
        } cases[] = {
            { trusted_secret, &trusted, 6, 100 }, /* different security version */
            { trusted_secret, &trusted, 5, 101 }, /* different release */
            { other_secret, &other, 5, 100 },     /* key the system does not trust */
            { trusted_secret, &trusted, 3, 100 }, /* below the minimum version */
        };
        size_t i;

        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            bm_size = make_boot_manifest(bm, cases[i].secret, cases[i].key,
                                         cases[i].svn, cases[i].release);
            base_manifest(&m);
            if (cases[i].svn == 3u)
                m.security_version = 3, c.minimum_svn = 3;
            set_entry(&m.entries[0], STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST, "boot.manifest",
                      bm, bm_size);
            size = build(&m, bytes, trusted_secret);
            CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
            if (cases[i].svn == 3u)
                c.minimum_svn = 4;
            CHECK(starstruck_update_manifest_check_boot_manifest(&out, bm, bm_size, &c) ==
                  STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST);
            base_context(&c);
        }
    }

    /* An update listing something that is not a boot manifest at all. */
    base_manifest(&m);
    set_entry(&m.entries[0], STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST, "boot.manifest",
              initrd, 200);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(starstruck_update_manifest_check_boot_manifest(&out, initrd, 200, &c) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST);
}

/* Random garbage behind a valid-looking header must never crash or pass. */
static void test_random(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t good[MAXSZ];
    uint8_t bytes[MAXSZ];
    size_t size;
    unsigned int round;
    unsigned int passed = 0;

    base_manifest(&m);
    base_context(&c);
    size = build(&m, good, trusted_secret);
    srand(12345u);
    for (round = 0; round < 20000u; ++round) {
        size_t n = (size_t)rand() % (MAXSZ + 1u);
        size_t i;
        unsigned int edits = 1u + (unsigned int)rand() % 6u;

        memcpy(bytes, good, size);
        if (round % 2u == 0u) {
            for (i = 0; i < edits; ++i)
                bytes[(size_t)rand() % size] = (uint8_t)rand();
            n = size;
        } else {
            for (i = 80; i < n; ++i)
                bytes[i] = (uint8_t)rand();
        }
        if (starstruck_update_manifest_verify(bytes, n, &c, &out) == OK) {
            ++passed;
            CHECK(n == size && memcmp(bytes, good, size) == 0);
        }
    }
    (void)passed;
}

/* ---- WRAITH definitions bundles ---------------------------------------- */

static uint8_t defs_file[256];

/* A file with a valid "SSWD" header (WRAITH.md §4); the tables are WRAITH's
 * business, this checker only reads the header. */
static void make_defs(uint64_t version, size_t size)
{
    size_t i;

    memset(defs_file, 0, sizeof(defs_file));
    memcpy(defs_file, "SSWD", 4);
    defs_file[4] = 1;
    defs_file[6] = 64;
    for (i = 0; i < 8; ++i)
        defs_file[8 + i] = (uint8_t)(version >> (8 * i));
    defs_file[48] = (uint8_t)size;
    defs_file[49] = (uint8_t)(size >> 8);
    for (i = 64; i < size; ++i)
        defs_file[i] = (uint8_t)(i * 5u);
}

static void defs_manifest(struct starstruck_update_manifest *m, uint64_t version)
{
    memset(m, 0, sizeof(*m));
    memcpy(m->key_id, trusted.key_id, sizeof(m->key_id));
    m->bundle_kind = STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS;
    m->release_id = version;
    m->issued_at = ISSUED;
    m->expires_at = EXPIRES;
    m->entry_count = 1;
    make_defs(version, 200);
    set_entry(&m->entries[0], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
              STARSTRUCK_UPDATE_DEFINITIONS_NAME, defs_file, 200);
}

static void defs_context(struct starstruck_update_context *c)
{
    base_context(c);
    c->installed_definitions_version = 40;
    /* A definitions bundle ignores release rules entirely. */
    c->minimum_svn = 99;
    c->installed_release_id = 999;
    c->slot_layout_version = 0;
}

static void test_definitions_bundle(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    size_t size;
    uint64_t version = 7;

    defs_manifest(&m, 41);
    defs_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(size == 80u + 160u + 64u);
    CHECK(bytes[66] == 1u && bytes[67] == 0u);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(out.bundle_kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS);
    CHECK(out.release_id == 41u && out.entry_count == 1u);
    CHECK(starstruck_update_manifest_find(&out, STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST) == NULL);
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 200, &version) == OK);
    CHECK(version == 41u);

    /* Only newer definitions (WRAITH.md §5.3). */
    c.installed_definitions_version = 41;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER);
    c.installed_definitions_version = 500;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER);
    defs_context(&c);

    /* Same freshness rules as a release. */
    c.now = EXPIRES;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED);
    c.now = 0;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_CLOCK_UNKNOWN);
    c.allow_stale = 1;
    CHECK(verify_with(&m, &c) == OK);
    c.installed_definitions_version = 41;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER);
    defs_context(&c);

    /* Signed by an unknown key. */
    size = build(&m, bytes, other_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_SIGNATURE);

    /* Release fields must stay zero, and a version is required. */
    defs_manifest(&m, 41);
    m.security_version = 1;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);
    defs_manifest(&m, 41);
    m.minimum_from_release = 1;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);
    defs_manifest(&m, 41);
    m.slot_layout_version = 1;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);
    defs_manifest(&m, 0);
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_KIND);

    /* Exactly one entry, the definitions file, under its fixed name. */
    defs_manifest(&m, 41);
    m.entry_count = 2;
    set_entry(&m.entries[1], STARSTRUCK_UPDATE_FILE_SYSTEM, "extra.bin", "x", 1);
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT);
    defs_manifest(&m, 41);
    m.entries[0].role = STARSTRUCK_UPDATE_FILE_KERNEL;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    defs_manifest(&m, 41);
    m.entries[0].role = STARSTRUCK_UPDATE_FILE_SYSTEM;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ROLE);
    defs_manifest(&m, 41);
    memset(m.entries[0].name, 0, sizeof(m.entries[0].name));
    memcpy(m.entries[0].name, "kernel.elf", 10);
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    defs_manifest(&m, 41);
    m.entries[0].file_size = STARSTRUCK_UPDATE_DEFINITIONS_MAX_SIZE + 1u;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
    m.entries[0].file_size = STARSTRUCK_UPDATE_DEFINITIONS_MAX_SIZE;
    CHECK(verify_with(&m, &c) == OK);
    m.entries[0].file_size = 63;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_SIZE);
}

static void test_definitions_file(void)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest out;
    struct starstruck_update_context c;
    uint8_t bytes[MAXSZ];
    size_t size;
    uint64_t version = 99;

    defs_manifest(&m, 41);
    defs_context(&c);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);

    /* A changed byte anywhere fails the SHA-512 first. */
    defs_file[150] ^= 1u;
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 200, &version) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
    CHECK(version == 0u);
    defs_file[150] ^= 1u;
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 199, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH);
    CHECK(starstruck_update_manifest_check_definitions(NULL, defs_file, 200, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);
    CHECK(starstruck_update_manifest_check_definitions(&out, NULL, 200, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_ARGUMENT);

    /* Signed correctly, but the file says another version: refused, so a
     * signed bundle can't smuggle older definitions under a newer number. */
    defs_manifest(&m, 41);
    make_defs(40, 200);
    set_entry(&m.entries[0], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
              STARSTRUCK_UPDATE_DEFINITIONS_NAME, defs_file, 200);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 200, &version) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS);

    /* Header problems, each signed into a fresh bundle. */
    {
        static const size_t offsets[] = { 0, 3, 4, 5, 6, 7, 48, 49 };
        size_t k;

        for (k = 0; k < sizeof(offsets) / sizeof(offsets[0]); ++k) {
            defs_manifest(&m, 41);
            defs_file[offsets[k]] ^= 0x40u;
            set_entry(&m.entries[0], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
                      STARSTRUCK_UPDATE_DEFINITIONS_NAME, defs_file, 200);
            size = build(&m, bytes, trusted_secret);
            CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
            CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 200, NULL) ==
                  STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS);
        }
    }

    /* Inside a system bundle: optional, at most one, its own version. */
    base_manifest(&m);
    base_context(&c);
    make_defs(12345, 120);
    set_entry(&m.entries[3], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
              STARSTRUCK_UPDATE_DEFINITIONS_NAME, defs_file, 120);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(out.bundle_kind == STARSTRUCK_UPDATE_BUNDLE_SYSTEM);
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 120, &version) == OK);
    CHECK(version == 12345u);
    m.entry_count = 5;
    set_entry(&m.entries[4], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
              "wraith.defs", defs_file, 120);
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_DUPLICATE_NAME);
    /* The name is reserved for the definitions file. */
    base_manifest(&m);
    set_entry(&m.entries[3], STARSTRUCK_UPDATE_FILE_SYSTEM,
              STARSTRUCK_UPDATE_DEFINITIONS_NAME, defs_file, 120);
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_NAME);
    /* No definitions in the bundle. */
    base_manifest(&m);
    size = build(&m, bytes, trusted_secret);
    CHECK(starstruck_update_manifest_verify(bytes, size, &c, &out) == OK);
    CHECK(starstruck_update_manifest_check_definitions(&out, defs_file, 120, NULL) ==
          STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE);
    /* A definitions-only bundle is not a release: it has no kernel. */
    defs_manifest(&m, 41);
    m.bundle_kind = STARSTRUCK_UPDATE_BUNDLE_SYSTEM;
    CHECK(verify_with(&m, &c) == STARSTRUCK_UPDATE_MANIFEST_ERR_ENTRY_COUNT);
}

int main(void)
{
    size_t i;

    make_key(&trusted, trusted_secret, 0x11);
    make_key(&other, other_secret, 0x22);
    for (i = 0; i < sizeof(kernel); ++i)
        kernel[i] = (uint8_t)(i * 7u + 3u);
    for (i = 0; i < sizeof(initrd); ++i)
        initrd[i] = (uint8_t)(i * 13u + 1u);
    for (i = 0; i < sizeof(system_image); ++i)
        system_image[i] = (uint8_t)(i * 31u + 5u);
    boot_manifest_size = make_boot_manifest(boot_manifest, trusted_secret, &trusted, 5, 100);

    test_good();
    test_arguments();
    test_sizes();
    test_every_bit();
    test_keys();
    test_clock();
    test_version_rules();
    test_format();
    test_names();
    test_files();
    test_boot_manifest();
    test_definitions_bundle();
    test_definitions_file();
    test_random();

    if (failures != 0u) {
        (void)fprintf(stderr, "update manifest tests: %u of %lu checks failed\n",
                      failures, checks);
        return 1;
    }
    (void)printf("update manifest tests passed (%lu checks)\n", checks);
    return 0;
}
