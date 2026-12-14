#include "boot_verify.h"
#include "monocypher-ed25519.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

#define HDR 64u
#define ENT 160u
#define SIG 64u

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    put_u16(p, (uint16_t)v);
    put_u16(p + 2, (uint16_t)(v >> 16));
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)v);
    put_u32(p + 4, (uint32_t)(v >> 32));
}

static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = 0;

    while (hex[0] != '\0' && hex[1] != '\0') {
        unsigned int byte;
        (void)sscanf(hex, "%2x", &byte);
        out[n++] = (uint8_t)byte;
        hex += 2;
    }
    return n;
}

/* ---- Known-answer tests: prove the vendored code is the real thing. ---- */

struct ed25519_vector {
    const char *seed;
    const char *public_key;
    const char *message;
    const char *signature;
};

/* RFC 8032, section 7.1, tests 1 to 3. */
static const struct ed25519_vector rfc8032[] = {
    {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
     "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
    {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
     "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
    {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
     "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
     "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
};

static void test_known_answers(void)
{
    size_t v;

    for (v = 0; v < sizeof(rfc8032) / sizeof(rfc8032[0]); ++v) {
        uint8_t seed[32], public_key[32], expected_public[32];
        uint8_t secret_key[64], signature[64], expected_sig[64], message[8];
        size_t message_size;
        size_t bit;

        unhex(seed, rfc8032[v].seed);
        unhex(expected_public, rfc8032[v].public_key);
        message_size = unhex(message, rfc8032[v].message);
        unhex(expected_sig, rfc8032[v].signature);

        crypto_ed25519_key_pair(secret_key, public_key, seed);
        CHECK(memcmp(public_key, expected_public, 32) == 0);
        crypto_ed25519_sign(signature, secret_key, message, message_size);
        CHECK(memcmp(signature, expected_sig, 64) == 0);
        CHECK(crypto_ed25519_check(expected_sig, expected_public, message,
                                   message_size) == 0);

        /* Any single flipped bit in the signature must be rejected. */
        for (bit = 0; bit < 512; ++bit) {
            expected_sig[bit / 8] ^= (uint8_t)(1u << (bit % 8));
            CHECK(crypto_ed25519_check(expected_sig, expected_public, message,
                                       message_size) != 0);
            expected_sig[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        }
        if (message_size > 0u) {
            message[0] ^= 1u;
            CHECK(crypto_ed25519_check(expected_sig, expected_public, message,
                                       message_size) != 0);
        }
    }
}

static void test_sha512(void)
{
    uint8_t hash[64], expected[64];

    /* FIPS 180-2 examples. */
    starstruck_boot_hash_image("", 0, hash);
    unhex(expected, "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                    "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    CHECK(memcmp(hash, expected, 64) == 0);

    starstruck_boot_hash_image("abc", 3, hash);
    unhex(expected, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    CHECK(memcmp(hash, expected, 64) == 0);
}

/* ---- Signed manifests. ---- */

static uint8_t kernel_image[3000];
static uint8_t recovery_image[777];

struct test_key {
    uint8_t secret_key[64];
    struct starstruck_boot_key trusted;
};

static void make_key(struct test_key *key, uint8_t seed_fill)
{
    uint8_t seed[32];

    memset(seed, seed_fill, sizeof(seed));
    crypto_ed25519_key_pair(key->secret_key, key->trusted.public_key, seed);
    starstruck_boot_key_id(key->trusted.public_key, key->trusted.key_id);
}

static void set_entry(uint8_t *e, uint32_t role, const uint8_t *image,
                      size_t image_size, const char *path)
{
    memset(e, 0, ENT);
    put_u32(e, role);
    put_u64(e + 8, image_size);
    starstruck_boot_hash_image(image, image_size, e + 16);
    memcpy(e + 80, path, strlen(path));
}

/* Builds and signs a two-entry manifest; returns its size. */
static size_t build_signed(uint8_t *buf, const struct test_key *key,
                           uint32_t svn)
{
    const size_t total = HDR + 2u * ENT + SIG;

    memset(buf, 0, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE);
    put_u32(buf + 0, STARSTRUCK_BOOT_MANIFEST_MAGIC);
    put_u16(buf + 4, STARSTRUCK_BOOT_MANIFEST_VERSION);
    put_u16(buf + 6, HDR);
    put_u32(buf + 8, (uint32_t)total);
    put_u16(buf + 12, 2u);
    put_u16(buf + 14, ENT);
    memcpy(buf + 24, key->trusted.key_id, 8);
    put_u32(buf + 32, svn);
    put_u64(buf + 40, 42u);
    memset(buf + 48, 0xB1, 16);
    set_entry(buf + HDR, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL, kernel_image,
              sizeof(kernel_image), "\\EFI\\STARSTRUCK\\KERNEL.ELF");
    set_entry(buf + HDR + ENT, STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY,
              recovery_image, sizeof(recovery_image),
              "\\EFI\\STARSTRUCK\\SENTINEL.ELF");
    crypto_ed25519_sign(buf + total - SIG, key->secret_key, buf, total - SIG);
    return total;
}

static int all_zero(const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;

    for (i = 0; i < size; ++i)
        if (p[i] != 0u)
            return 0;
    return 1;
}

static void test_signed_manifest(void)
{
    struct test_key good, other;
    struct starstruck_boot_key keys[2];
    struct starstruck_boot_manifest m;
    enum starstruck_boot_manifest_result detail;
    const struct starstruck_boot_manifest_entry *kernel;
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
    size_t size, i;

    for (i = 0; i < sizeof(kernel_image); ++i)
        kernel_image[i] = (uint8_t)(i * 7u + 3u);
    for (i = 0; i < sizeof(recovery_image); ++i)
        recovery_image[i] = (uint8_t)(i * 13u + 1u);

    make_key(&good, 0x5A);
    make_key(&other, 0xA5);
    keys[0] = other.trusted;
    keys[1] = good.trusted;
    size = build_signed(buf, &good, 9u);

    /* Valid: second key in the table, SVN at and below the minimum. */
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 2, 0u, &m, &detail) ==
          STARSTRUCK_BOOT_VERIFY_OK);
    CHECK(detail == STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(m.security_version == 9u && m.entry_count == 2u);
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 2, 9u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_OK);

    /* Images: right bytes pass; one changed byte or a wrong size fails. */
    kernel = starstruck_boot_manifest_find(&m, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL);
    CHECK(kernel != NULL);
    CHECK(starstruck_boot_verify_image(kernel, kernel_image, sizeof(kernel_image)) ==
          STARSTRUCK_BOOT_VERIFY_OK);
    kernel_image[1234] ^= 0x40u;
    CHECK(starstruck_boot_verify_image(kernel, kernel_image, sizeof(kernel_image)) ==
          STARSTRUCK_BOOT_VERIFY_ERR_IMAGE);
    kernel_image[1234] ^= 0x40u;
    CHECK(starstruck_boot_verify_image(kernel, kernel_image, sizeof(kernel_image) - 1u) ==
          STARSTRUCK_BOOT_VERIFY_ERR_IMAGE);
    CHECK(starstruck_boot_verify_image(kernel, recovery_image, sizeof(recovery_image)) ==
          STARSTRUCK_BOOT_VERIFY_ERR_IMAGE);
    CHECK(starstruck_boot_verify_image(NULL, kernel_image, 1u) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT);
    CHECK(starstruck_boot_verify_image(kernel, NULL, 1u) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT);

    /* Rollback: signed correctly but older than the stored minimum. */
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 2, 10u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ROLLBACK);
    CHECK(all_zero(&m, sizeof(m)));

    /* Unknown key: not in the table at all, or no table. */
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 1, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY);
    CHECK(all_zero(&m, sizeof(m)));
    CHECK(starstruck_boot_verify_manifest(buf, size, NULL, 0, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY);

    /* A table entry that claims the right id for the wrong key is ignored. */
    keys[0] = other.trusted;
    memcpy(keys[0].key_id, good.trusted.key_id, 8);
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 1, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY);
    keys[0] = other.trusted;

    /* Signed by another key but labelled with ours. */
    {
        uint8_t forged[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
        memcpy(forged, buf, size);
        crypto_ed25519_sign(forged + size - SIG, other.secret_key, forged,
                            size - SIG);
        CHECK(starstruck_boot_verify_manifest(forged, size, keys, 2, 0u, &m, NULL) ==
              STARSTRUCK_BOOT_VERIFY_ERR_SIGNATURE);
        CHECK(all_zero(&m, sizeof(m)));
    }

    /* Every single changed byte anywhere in the file must fail. Changes in
     * the signed part fail the format check or the signature; changes in
     * the signature fail the signature. */
    for (i = 0; i < size; ++i) {
        enum starstruck_boot_verify_result r;

        buf[i] ^= 0x01u;
        r = starstruck_boot_verify_manifest(buf, size, keys, 2, 0u, &m, &detail);
        CHECK(r != STARSTRUCK_BOOT_VERIFY_OK);
        CHECK(all_zero(&m, sizeof(m)));
        if (i >= size - SIG)
            CHECK(r == STARSTRUCK_BOOT_VERIFY_ERR_SIGNATURE);
        if (r == STARSTRUCK_BOOT_VERIFY_ERR_FORMAT)
            CHECK(detail != STARSTRUCK_BOOT_MANIFEST_OK);
        buf[i] ^= 0x01u;
    }

    /* Format errors report the structure check's reason. */
    CHECK(starstruck_boot_verify_manifest(buf, size - 1u, keys, 2, 0u, &m, &detail) ==
          STARSTRUCK_BOOT_VERIFY_ERR_FORMAT);
    CHECK(detail == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);

    /* Arguments. */
    CHECK(starstruck_boot_verify_manifest(NULL, size, keys, 2, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT);
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 2, 0u, NULL, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT);
    CHECK(starstruck_boot_verify_manifest(buf, size, NULL, 2, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT);

    /* And the untouched file still verifies. */
    CHECK(starstruck_boot_verify_manifest(buf, size, keys, 2, 0u, &m, NULL) ==
          STARSTRUCK_BOOT_VERIFY_OK);
}

int main(void)
{
    test_known_answers();
    test_sha512();
    test_signed_manifest();
    if (failures != 0u) {
        (void)fprintf(stderr, "%u boot verify check(s) failed\n", failures);
        return 1;
    }
    (void)printf("Boot verify tests passed\n");
    return 0;
}
