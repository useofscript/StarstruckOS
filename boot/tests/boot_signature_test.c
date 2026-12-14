#include "boot_signature.h"
#include "boot_manifest_writer.h"
#include "monocypher-ed25519.h"

#include <stdio.h>
#include <string.h>

static unsigned int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static uint8_t kernel[4096];
static uint8_t secret_key[64];
static struct starstruck_boot_key trusted;

static const char kernel_path[] = "\\EFI\\STARSTRUCK\\kernel.elf";

static size_t make_manifest(uint8_t *out, uint32_t svn, const char *listed_path)
{
    struct starstruck_boot_manifest m;
    size_t size;

    memset(&m, 0, sizeof(m));
    m.version = STARSTRUCK_BOOT_MANIFEST_VERSION;
    memcpy(m.key_id, trusted.key_id, sizeof(m.key_id));
    m.security_version = svn;
    m.release_id = 2026u;
    m.entry_count = 1;
    m.entries[0].role = STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL;
    m.entries[0].image_size = sizeof(kernel);
    starstruck_boot_hash_image(kernel, sizeof(kernel), m.entries[0].sha512);
    memcpy(m.entries[0].path, listed_path, strlen(listed_path));
    size = starstruck_boot_manifest_write(&m, out, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE);
    crypto_ed25519_sign(out + size - 64, secret_key, out, size - 64);
    return size;
}

static struct starstruck_boot_signature_result run(
    const struct starstruck_boot_signature_policy *policy,
    const uint8_t *manifest, size_t manifest_size, const char *path,
    const uint8_t *image, size_t image_size)
{
    struct starstruck_boot_signature_result r;

    memset(&r, 0xA5, sizeof(r));
    starstruck_boot_signature_check(policy, manifest, manifest_size, path,
                                    image, image_size, &r);
    return r;
}

/* Checks one failing case under both policies. */
static void expect_failure(const uint8_t *manifest, size_t manifest_size,
                           const char *path, const uint8_t *image,
                           size_t image_size, uint32_t minimum_svn,
                           enum starstruck_boot_signature_reason reason)
{
    struct starstruck_boot_signature_policy policy = {&trusted, 1, minimum_svn, 0};
    struct starstruck_boot_signature_result r;

    r = run(&policy, manifest, manifest_size, path, image, image_size);
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_BOOT_UNVERIFIED);
    CHECK(r.reason == reason);
    CHECK(r.security_version == 0u && r.release_id == 0u);

    policy.enforce = 1;
    r = run(&policy, manifest, manifest_size, path, image, image_size);
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);
    CHECK(r.reason == reason);
}

int main(void)
{
    struct starstruck_boot_signature_policy policy;
    struct starstruck_boot_signature_result r;
    uint8_t manifest[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
    uint8_t seed[32];
    size_t size, i;

    for (i = 0; i < sizeof(kernel); ++i)
        kernel[i] = (uint8_t)(i * 31u + 7u);
    memset(seed, 0x42, sizeof(seed));
    crypto_ed25519_key_pair(secret_key, trusted.public_key, seed);
    starstruck_boot_key_id(trusted.public_key, trusted.key_id);

    size = make_manifest(manifest, 5u, kernel_path);

    /* Verified, with or without enforcement; path case does not matter. */
    policy.keys = &trusted;
    policy.key_count = 1;
    policy.minimum_svn = 5u;
    policy.enforce = 0;
    r = run(&policy, manifest, size, kernel_path, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_BOOT_VERIFIED);
    CHECK(r.reason == STARSTRUCK_BOOT_SIGNATURE_REASON_NONE);
    CHECK(r.security_version == 5u && r.release_id == 2026u);
    CHECK(r.format_error == STARSTRUCK_BOOT_MANIFEST_OK);
    policy.enforce = 1;
    r = run(&policy, manifest, size, "\\efi\\starstruck\\KERNEL.ELF", kernel,
            sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_BOOT_VERIFIED);

    /* Each failure: warn when not enforcing, refuse when enforcing. */
    expect_failure(NULL, 0, kernel_path, kernel, sizeof(kernel), 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_NO_MANIFEST);
    expect_failure(manifest, size - 1u, kernel_path, kernel, sizeof(kernel), 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_FORMAT);
    expect_failure(manifest, size, kernel_path, kernel, sizeof(kernel), 6u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_ROLLBACK);
    expect_failure(manifest, size, "\\EFI\\STARSTRUCK\\other.elf", kernel,
                   sizeof(kernel), 0u, STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED);
    expect_failure(manifest, size, "\\EFI\\STARSTRUCK\\kernel.el", kernel,
                   sizeof(kernel), 0u, STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED);
    expect_failure(manifest, size, "\\EFI\\STARSTRUCK\\kernel.elfx", kernel,
                   sizeof(kernel), 0u, STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED);
    expect_failure(manifest, size, kernel_path, kernel, sizeof(kernel) - 1u, 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_IMAGE);
    kernel[100] ^= 0x80u;
    expect_failure(manifest, size, kernel_path, kernel, sizeof(kernel), 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_IMAGE);
    kernel[100] ^= 0x80u;
    manifest[40] ^= 1u; /* release_id: signed, so the signature breaks */
    expect_failure(manifest, size, kernel_path, kernel, sizeof(kernel), 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_SIGNATURE);
    manifest[40] ^= 1u;
    manifest[24] ^= 1u; /* key_id */
    expect_failure(manifest, size, kernel_path, kernel, sizeof(kernel), 0u,
                   STARSTRUCK_BOOT_SIGNATURE_REASON_UNKNOWN_KEY);
    manifest[24] ^= 1u;

    /* Structure errors carry their detail. */
    policy.enforce = 1;
    policy.minimum_svn = 0u;
    r = run(&policy, manifest, size - 1u, kernel_path, kernel, sizeof(kernel));
    CHECK(r.format_error == STARSTRUCK_BOOT_MANIFEST_ERR_SIZE);

    /* No trusted keys built in. */
    policy.keys = NULL;
    policy.key_count = 0;
    policy.enforce = 0;
    r = run(&policy, manifest, size, kernel_path, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_BOOT_UNVERIFIED);
    CHECK(r.reason == STARSTRUCK_BOOT_SIGNATURE_REASON_NO_KEYS);
    policy.enforce = 1;
    r = run(&policy, manifest, size, kernel_path, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);

    /* Bad arguments are always refused, even when not enforcing. */
    policy.keys = &trusted;
    policy.key_count = 1;
    policy.enforce = 0;
    r = run(&policy, manifest, size, NULL, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);
    CHECK(r.reason == STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT);
    r = run(&policy, manifest, size, kernel_path, NULL, 10u);
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);
    r = run(NULL, manifest, size, kernel_path, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);
    policy.keys = NULL;
    r = run(&policy, manifest, size, kernel_path, kernel, sizeof(kernel));
    CHECK(r.decision == STARSTRUCK_BOOT_SIGNATURE_REFUSE);
    starstruck_boot_signature_check(&policy, manifest, size, kernel_path,
                                    kernel, sizeof(kernel), NULL);

    /* Every reason has text. */
    for (i = 0; i <= 10u; ++i)
        CHECK(starstruck_boot_signature_reason_text(
                  (enum starstruck_boot_signature_reason)i) != NULL);

    if (failures != 0u) {
        (void)fprintf(stderr, "%u boot signature policy check(s) failed\n", failures);
        return 1;
    }
    (void)printf("Boot signature policy tests passed\n");
    return 0;
}
