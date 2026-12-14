#include "boot_manifest.h"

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

static uint8_t *entry_at(uint8_t *buf, unsigned int index)
{
    return buf + HDR + index * ENT;
}

static void set_entry(uint8_t *buf, unsigned int index, uint32_t role,
                      uint64_t size, uint8_t hash_fill, const char *path)
{
    uint8_t *e = entry_at(buf, index);

    memset(e, 0, ENT);
    put_u32(e, role);
    put_u64(e + 8, size);
    memset(e + 16, hash_fill, 64);
    memcpy(e + 80, path, strlen(path));
}

/* Builds a valid manifest with `count` entries (1..3); returns its size. */
static size_t build(uint8_t *buf, unsigned int count)
{
    const size_t total = HDR + count * ENT + SIG;

    memset(buf, 0, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u);
    put_u32(buf + 0, STARSTRUCK_BOOT_MANIFEST_MAGIC);
    put_u16(buf + 4, STARSTRUCK_BOOT_MANIFEST_VERSION);
    put_u16(buf + 6, HDR);
    put_u32(buf + 8, (uint32_t)total);
    put_u16(buf + 12, (uint16_t)count);
    put_u16(buf + 14, ENT);
    memcpy(buf + 24, "KEY-0001", 8);
    put_u32(buf + 32, 7u);
    put_u64(buf + 40, UINT64_C(0x0102030405060708));
    memset(buf + 48, 0xB1, 16);

    set_entry(buf, 0, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL, 123456u, 0x11,
              "\\EFI\\STARSTRUCK\\KERNEL.ELF");
    if (count > 1u)
        set_entry(buf, 1, STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY, 654321u,
                  0x22, "\\EFI\\STARSTRUCK\\SENTINEL.ELF");
    if (count > 2u)
        set_entry(buf, 2, STARSTRUCK_BOOT_MANIFEST_ROLE_INITRD, 4096u, 0x33,
                  "\\EFI\\STARSTRUCK\\INITRD.IMG");
    memset(buf + total - SIG, 0x5A, SIG);
    return total;
}

static enum starstruck_boot_manifest_result parse(const uint8_t *buf,
                                                  size_t size)
{
    struct starstruck_boot_manifest m;

    return starstruck_boot_manifest_parse(buf, size, &m);
}

static enum starstruck_boot_manifest_result parse_with_path(const char *path)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    const size_t size = build(buf, 1);

    set_entry(buf, 0, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL, 10u, 0x11, path);
    return parse(buf, size);
}

static void test_valid(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    struct starstruck_boot_manifest m;
    const struct starstruck_boot_manifest_entry *kernel;
    const struct starstruck_boot_manifest_entry *recovery;
    uint8_t hash[64];
    const size_t size = build(buf, 3);

    CHECK(starstruck_boot_manifest_parse(buf, size, &m) ==
          STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(m.version == 1u);
    CHECK(memcmp(m.key_id, "KEY-0001", 8) == 0);
    CHECK(m.security_version == 7u);
    CHECK(m.release_id == UINT64_C(0x0102030405060708));
    CHECK(m.build_id[0] == 0xB1 && m.build_id[15] == 0xB1);
    CHECK(m.entry_count == 3u);
    CHECK(m.signed_size == size - SIG);
    CHECK(m.signature[0] == 0x5A && m.signature[63] == 0x5A);

    kernel = starstruck_boot_manifest_find(&m, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL);
    recovery = starstruck_boot_manifest_find(&m, STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY);
    CHECK(kernel != NULL && kernel->image_size == 123456u);
    CHECK(kernel != NULL && strcmp(kernel->path, "\\EFI\\STARSTRUCK\\KERNEL.ELF") == 0);
    CHECK(recovery != NULL && recovery->sha512[0] == 0x22);
    CHECK(starstruck_boot_manifest_find(&m, 99u) == NULL);
    CHECK(starstruck_boot_manifest_find(NULL, 1u) == NULL);

    /* Anti-rollback. */
    CHECK(starstruck_boot_manifest_check_svn(&m, 0u) == STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(starstruck_boot_manifest_check_svn(&m, 7u) == STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(starstruck_boot_manifest_check_svn(&m, 8u) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_SVN_TOO_LOW);
    CHECK(starstruck_boot_manifest_check_svn(NULL, 0u) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);

    /* Image comparison. */
    memset(hash, 0x11, sizeof(hash));
    CHECK(starstruck_boot_manifest_check_image(kernel, 123456u, hash) ==
          STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(starstruck_boot_manifest_check_image(kernel, 123455u, hash) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_MISMATCH);
    hash[63] ^= 1u;
    CHECK(starstruck_boot_manifest_check_image(kernel, 123456u, hash) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_MISMATCH);
    CHECK(starstruck_boot_manifest_check_image(NULL, 1u, hash) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);
    CHECK(starstruck_boot_manifest_check_image(kernel, 1u, NULL) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);

    /* Kernel-only manifest is valid too. */
    CHECK(parse(buf, build(buf, 1)) == STARSTRUCK_BOOT_MANIFEST_OK);
}

static void test_arguments_and_size(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    struct starstruck_boot_manifest m;
    size_t size = build(buf, 2);
    size_t cut;

    CHECK(starstruck_boot_manifest_parse(buf, size, NULL) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);
    memset(&m, 0xFF, sizeof(m));
    CHECK(starstruck_boot_manifest_parse(NULL, size, &m) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);
    CHECK(m.entry_count == 0u); /* output is cleared on failure */

    /* Every shorter prefix and one extra byte are rejected. */
    for (cut = 0; cut < size; ++cut)
        CHECK(parse(buf, cut) != STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(parse(buf, size + 1u) == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);

    /* Declared total size must match. */
    put_u32(buf + 8, (uint32_t)size + 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);
    put_u32(buf + 8, 0xFFFFFFFFu);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);

    /* Failure leaves no partial data behind. */
    memset(&m, 0xFF, sizeof(m));
    CHECK(starstruck_boot_manifest_parse(buf, size, &m) != STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(m.entry_count == 0u && m.security_version == 0u && m.entries[0].role == 0u);
    CHECK(starstruck_boot_manifest_check_svn(&m, 0u) ==
          STARSTRUCK_BOOT_MANIFEST_ERR_ARGUMENT);
}

static void test_header_fields(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    size_t size;

    size = build(buf, 1); buf[0] ^= 1u;
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_MAGIC);
    size = build(buf, 1); put_u16(buf + 4, 2u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_VERSION);
    size = build(buf, 1); put_u16(buf + 6, 65u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_LAYOUT);
    size = build(buf, 1); put_u16(buf + 14, 64u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_LAYOUT);
    size = build(buf, 1); put_u32(buf + 16, 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED);
    size = build(buf, 1); put_u32(buf + 20, 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED);
    size = build(buf, 1); put_u32(buf + 36, 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED);
    size = build(buf, 1); put_u16(buf + 12, 0u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_ENTRY_COUNT);
    size = build(buf, 1); put_u16(buf + 12, 5u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_ENTRY_COUNT);
    size = build(buf, 1); put_u16(buf + 12, 0xFFFFu);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_ENTRY_COUNT);
    /* Entry count says 2 but the buffer holds only 1. */
    size = build(buf, 1); put_u16(buf + 12, 2u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);
}

static void test_entries(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    size_t size;

    size = build(buf, 1); put_u32(entry_at(buf, 0), 0u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_ROLE);
    size = build(buf, 1); put_u32(entry_at(buf, 0), 4u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_ROLE);
    size = build(buf, 1); put_u32(entry_at(buf, 0) + 4, 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_RESERVED);
    size = build(buf, 1); put_u64(entry_at(buf, 0) + 8, 0u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_SIZE);
    size = build(buf, 1);
    put_u64(entry_at(buf, 0) + 8, STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE + 1u);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_SIZE);
    size = build(buf, 1);
    put_u64(entry_at(buf, 0) + 8, STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_OK);
    size = build(buf, 1); put_u64(entry_at(buf, 0) + 8, UINT64_MAX);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_IMAGE_SIZE);

    /* No kernel. */
    size = build(buf, 2);
    put_u32(entry_at(buf, 0), STARSTRUCK_BOOT_MANIFEST_ROLE_INITRD);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_NO_KERNEL);

    /* Two kernels. */
    size = build(buf, 2);
    put_u32(entry_at(buf, 1), STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_ROLE);

    /* Same file listed twice, differing only in letter case (FAT ignores case). */
    size = build(buf, 2);
    set_entry(buf, 1, STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY, 5u, 0x22,
              "\\efi\\starstruck\\kernel.elf");
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_DUPLICATE_PATH);
}

static void test_paths(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    size_t size;
    char long_path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE + 1u];

    CHECK(parse_with_path("\\K") == STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(parse_with_path("\\EFI\\boot-2_x.v1\\k.elf") == STARSTRUCK_BOOT_MANIFEST_OK);
    CHECK(parse_with_path("\\.hidden") == STARSTRUCK_BOOT_MANIFEST_OK);

    CHECK(parse_with_path("") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("EFI\\K") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("/EFI/K") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\..\\K") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\..") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\.\\K") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\\\K") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\K\\") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\K L") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\K:1") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
    CHECK(parse_with_path("\\EFI\\K\xC3\xA9") == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);

    /* 79 characters plus NUL fits; 80 characters with no NUL does not. */
    memset(long_path, 'A', sizeof(long_path));
    long_path[0] = '\\';
    long_path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE - 1u] = '\0';
    CHECK(parse_with_path(long_path) == STARSTRUCK_BOOT_MANIFEST_OK);
    long_path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE - 1u] = 'A';
    long_path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE] = '\0';
    size = build(buf, 1);
    memcpy(entry_at(buf, 0) + 80, long_path, STARSTRUCK_BOOT_MANIFEST_PATH_SIZE);
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);

    /* Hidden bytes after the terminating NUL are rejected. */
    size = build(buf, 1);
    entry_at(buf, 0)[80 + 79] = 'X';
    CHECK(parse(buf, size) == STARSTRUCK_BOOT_MANIFEST_ERR_PATH);
}

/* Small deterministic generator so the test gives the same result every run. */
static uint32_t next_random(uint32_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

/* Random corruption must never crash, and a success must still obey the rules. */
static void test_random_corruption(void)
{
    uint8_t buf[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 16u];
    struct starstruck_boot_manifest m;
    uint32_t state = 0x1234567u;
    unsigned int round;

    for (round = 0; round < 20000u; ++round) {
        const size_t size = build(buf, 1u + round % 3u);
        const unsigned int flips = 1u + next_random(&state) % 4u;
        unsigned int k;

        for (k = 0; k < flips; ++k)
            buf[next_random(&state) % size] ^= (uint8_t)(1u + next_random(&state) % 255u);

        if (starstruck_boot_manifest_parse(buf, size, &m) == STARSTRUCK_BOOT_MANIFEST_OK) {
            CHECK(m.entry_count >= 1u && m.entry_count <= 3u);
            CHECK(starstruck_boot_manifest_find(&m, STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL) != NULL);
            CHECK(m.signed_size + SIG == size);
            for (k = 0; k < m.entry_count; ++k) {
                CHECK(m.entries[k].path[0] == '\\');
                CHECK(m.entries[k].path[STARSTRUCK_BOOT_MANIFEST_PATH_SIZE - 1u] == '\0');
                CHECK(m.entries[k].image_size >= 1u &&
                      m.entries[k].image_size <= STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE);
            }
        } else {
            CHECK(m.entry_count == 0u);
        }
    }
}

int main(void)
{
    test_valid();
    test_arguments_and_size();
    test_header_fields();
    test_entries();
    test_paths();
    test_random_corruption();

    if (failures != 0u) {
        (void)fprintf(stderr, "%u boot-manifest test(s) failed\n", failures);
        return 1;
    }

    (void)puts("Boot manifest tests passed");
    return 0;
}
