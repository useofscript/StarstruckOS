/*
 * starstruck-boot-sign: host tool for boot manifests.
 *
 *   keygen SECRET_OUT PUBLIC_OUT
 *       Makes a new Ed25519 key pair from the system's random source.
 *       SECRET_OUT (64 bytes) is created with owner-only permissions and must
 *       not exist yet. Never commit a secret key.
 *
 *   keys-c [--require-signed] [--minimum-svn N] [PUBLIC ...]
 *       Prints the C source of the loader's trusted key table.
 *
 *   sign SECRET OUT --svn N [--release N] --image ROLE ESP_PATH FILE ...
 *       Writes a signed manifest listing each image (ROLE is kernel, initrd
 *       or recovery). The result is checked with the loader's own code
 *       before it is written.
 *
 *   verify PUBLIC MANIFEST [--minimum-svn N]
 *       Checks a manifest's structure, signature and version.
 *
 *   pack-update SECRET OUT_DIR --svn N --release N --from N
 *               --boot-manifest FILE --kernel FILE [--initrd FILE]
 *               [--system NAME FILE ...] [--definitions FILE]
 *               [--days D] [--issued T] [--layout N]
 *       Builds an update bundle (docs/security/UPDATE_MANIFEST.md): creates
 *       OUT_DIR (it must not exist yet), copies each file in under its bundle
 *       name, and writes a signed update.manifest listing them. --from is the
 *       oldest installed release that may upgrade; --days (default 30) sets
 *       the expiry after --issued (default now, seconds since 1970). The
 *       boot manifest must already be signed with the same key and carry the
 *       same SVN and release. The bundle is checked with the updater's own
 *       code before the tool reports success.
 *
 *   pack-definitions SECRET OUT_DIR --definitions FILE [--days D] [--issued T]
 *       Builds a definitions-only bundle for Fyxa WRAITH (docs/security/
 *       WRAITH.md §5): OUT_DIR gets wraith.defs and a signed update.manifest.
 *       The signed version is read from the file's own header, so the two
 *       always agree. Checked with the updater's own code before success.
 *
 *   verify-update PUBLIC DIR [--installed N] [--minimum-svn N] [--layout N]
 *                 [--definitions N] [--now T | --allow-stale]
 *       Checks a bundle the way the updater will: the manifest, then every
 *       listed file, the boot manifest and the definitions header.
 *       --definitions is the highest definitions version already installed.
 *
 *   key-list ROOT_SECRET OUT --sequence N --key PUBLIC USES DAYS ...
 *            [--days D] [--issued T]
 *       Writes a key list signed by the offline root key (docs/security/
 *       KEY_LIST.md). Each --key names a release key's public file, what it
 *       may sign (USES: boot, update, definitions, comma-separated) and for
 *       how many days from --issued (default now). The list itself expires
 *       after --days (default 90). OUT must not exist. Withdraw a key by
 *       writing a list with a higher --sequence that leaves it out.
 *
 *   verify-key-list ROOT_PUBLIC LIST [--minimum-sequence N] [--now T | --no-time]
 *       Checks a key list the way the updater (or, with --no-time, the
 *       loader) will, and prints its keys.
 *
 *   rotate-root OLD_SECRET NEW_SECRET OUT --number N [--issued T]
 *       Writes a root rotation record (docs/security/KEY_LIST.md#replacing-
 *       the-root-key) signed by both roots. Run on the offline machine.
 *
 *   verify-root-rotation CURRENT_ROOT_PUBLIC RECORD [--stored-number N]
 *                        [--write-new-public FILE]
 *       Checks a rotation record the way a machine will, prints the new
 *       root's key id, and can write its 32-byte public key to FILE.
 *
 *   With verify-update, --key-list LIST makes PUBLIC the root key: the
 *   bundle's signer must be in the list, allowed for that kind of bundle.
 *
 * Builds on Linux; uses only the C library and the vendored Monocypher.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "boot_manifest.h"
#include "boot_manifest_writer.h"
#include "boot_verify.h"
#include "key_list.h"
#include "key_list_writer.h"
#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "root_rotation.h"
#include "root_rotation_writer.h"
#include "update_manifest.h"
#include "update_manifest_writer.h"

static int fail(const char *message, const char *detail)
{
    (void)fprintf(stderr, "starstruck-boot-sign: %s%s%s\n", message,
                  detail != NULL ? ": " : "", detail != NULL ? detail : "");
    return 1;
}

/* Reads a whole file into a new buffer, at most max bytes. */
static int read_file(const char *path, uint8_t **data, size_t *size, size_t max)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buffer;
    long length;

    if (f == NULL)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (length = ftell(f)) < 0 ||
        (size_t)length > max || fseek(f, 0, SEEK_SET) != 0) {
        (void)fclose(f);
        return -1;
    }
    buffer = malloc((size_t)length + 1u);
    if (buffer == NULL ||
        fread(buffer, 1, (size_t)length, f) != (size_t)length) {
        free(buffer);
        (void)fclose(f);
        return -1;
    }
    (void)fclose(f);
    *data = buffer;
    *size = (size_t)length;
    return 0;
}

static int read_exact(const char *path, uint8_t *out, size_t size)
{
    uint8_t *data = NULL;
    size_t got = 0;

    if (read_file(path, &data, &got, size) != 0 || got != size) {
        free(data);
        return -1;
    }
    memcpy(out, data, size);
    crypto_wipe(data, got);
    free(data);
    return 0;
}

static int read_random(uint8_t *out, size_t size)
{
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got;

    if (f == NULL)
        return -1;
    got = fread(out, 1, size, f);
    (void)fclose(f);
    return got == size ? 0 : -1;
}

static int write_new_file(const char *path, const uint8_t *data, size_t size,
                          mode_t mode, int exclusive)
{
    int flags = O_WRONLY | O_CREAT | (exclusive ? O_EXCL : O_TRUNC);
    int fd = open(path, flags, mode);
    size_t done = 0;

    if (fd < 0)
        return -1;
    while (done < size) {
        ssize_t n = write(fd, data + done, size - done);
        if (n <= 0) {
            (void)close(fd);
            return -1;
        }
        done += (size_t)n;
    }
    return close(fd);
}

static int parse_u64(const char *text, uint64_t max, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;

    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || text[0] == '-' ||
        value > max)
        return -1;
    *out = (uint64_t)value;
    return 0;
}

static int cmd_keygen(int argc, char **argv)
{
    uint8_t seed[32], secret_key[64], public_key[32];
    int rc;

    if (argc != 2)
        return fail("usage: keygen SECRET_OUT PUBLIC_OUT", NULL);
    if (read_random(seed, sizeof(seed)) != 0)
        return fail("cannot read /dev/urandom", NULL);
    crypto_ed25519_key_pair(secret_key, public_key, seed);
    rc = write_new_file(argv[0], secret_key, sizeof(secret_key), 0600, 1);
    crypto_wipe(secret_key, sizeof(secret_key));
    if (rc != 0)
        return fail("cannot create secret key file (it must not exist yet)", argv[0]);
    if (write_new_file(argv[1], public_key, sizeof(public_key), 0644, 0) != 0)
        return fail("cannot write public key file", argv[1]);
    return 0;
}

static int cmd_keys_c(int argc, char **argv)
{
    uint64_t minimum_svn = 0;
    int require_signed = 0;
    int first_key = -1;
    int count = 0;
    int i;

    for (i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--require-signed") == 0) {
            require_signed = 1;
        } else if (strcmp(argv[i], "--minimum-svn") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], UINT32_MAX, &minimum_svn) != 0)
                return fail("bad --minimum-svn", argv[i]);
        } else {
            first_key = i;
            break;
        }
    }

    (void)printf("/* Generated by starstruck-boot-sign keys-c. Do not edit. */\n"
                 "#include \"trusted_keys.h\"\n\n"
                 "const struct starstruck_boot_key starstruck_trusted_boot_keys[] = {\n");
    for (i = first_key; first_key >= 0 && i < argc; ++i) {
        uint8_t public_key[32], key_id[8];
        int b;

        if (read_exact(argv[i], public_key, sizeof(public_key)) != 0)
            return fail("public key must be a 32-byte file", argv[i]);
        starstruck_boot_key_id(public_key, key_id);
        (void)printf("    {{");
        for (b = 0; b < 8; ++b)
            (void)printf("0x%02x%s", key_id[b], b < 7 ? ", " : "");
        (void)printf("},\n     {");
        for (b = 0; b < 32; ++b)
            (void)printf("0x%02x%s", public_key[b],
                         b == 31 ? "" : (b % 8 == 7 ? ",\n      " : ", "));
        (void)printf("}},\n");
        ++count;
    }
    if (count == 0)
        (void)printf("    {{0}, {0}}, /* placeholder; the count below is 0 */\n");
    (void)printf("};\n\n"
                 "const size_t starstruck_trusted_boot_key_count = %d;\n"
                 "const uint32_t starstruck_boot_minimum_svn = %lluu;\n"
                 "const int starstruck_boot_require_signed = %d;\n",
                 count, (unsigned long long)minimum_svn, require_signed);
    return 0;
}

static int parse_role(const char *name, uint32_t *role)
{
    if (strcmp(name, "kernel") == 0)
        *role = STARSTRUCK_BOOT_MANIFEST_ROLE_KERNEL;
    else if (strcmp(name, "initrd") == 0)
        *role = STARSTRUCK_BOOT_MANIFEST_ROLE_INITRD;
    else if (strcmp(name, "recovery") == 0)
        *role = STARSTRUCK_BOOT_MANIFEST_ROLE_RECOVERY;
    else
        return -1;
    return 0;
}

static int cmd_sign(int argc, char **argv)
{
    struct starstruck_boot_manifest m;
    struct starstruck_boot_manifest check;
    struct starstruck_boot_key key;
    enum starstruck_boot_manifest_result detail;
    uint8_t secret_key[64];
    uint8_t out[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE];
    uint64_t value;
    size_t size;
    int have_svn = 0;
    int i;

    if (argc < 2)
        return fail("usage: sign SECRET OUT --svn N [--release N] --image ROLE ESP_PATH FILE ...", NULL);
    memset(&m, 0, sizeof(m));
    m.version = STARSTRUCK_BOOT_MANIFEST_VERSION;

    for (i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--svn") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], UINT32_MAX, &value) != 0)
                return fail("bad --svn", argv[i]);
            m.security_version = (uint32_t)value;
            have_svn = 1;
        } else if (strcmp(argv[i], "--release") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], UINT64_MAX, &value) != 0)
                return fail("bad --release", argv[i]);
            m.release_id = value;
        } else if (strcmp(argv[i], "--image") == 0 && i + 3 < argc) {
            struct starstruck_boot_manifest_entry *e;
            uint8_t *data = NULL;
            size_t data_size = 0;

            if (m.entry_count >= STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES)
                return fail("too many images", NULL);
            e = &m.entries[m.entry_count];
            if (parse_role(argv[i + 1], &e->role) != 0)
                return fail("role must be kernel, initrd or recovery", argv[i + 1]);
            if (strlen(argv[i + 2]) >= STARSTRUCK_BOOT_MANIFEST_PATH_SIZE)
                return fail("ESP path too long", argv[i + 2]);
            memcpy(e->path, argv[i + 2], strlen(argv[i + 2]));
            if (read_file(argv[i + 3], &data, &data_size,
                          STARSTRUCK_BOOT_MANIFEST_MAX_IMAGE_SIZE) != 0)
                return fail("cannot read image (or larger than 512 MiB)", argv[i + 3]);
            e->image_size = data_size;
            starstruck_boot_hash_image(data, data_size, e->sha512);
            free(data);
            ++m.entry_count;
            i += 3;
        } else {
            return fail("unknown or incomplete option", argv[i]);
        }
    }
    if (!have_svn)
        return fail("--svn is required", NULL);

    if (read_exact(argv[0], secret_key, sizeof(secret_key)) != 0)
        return fail("secret key must be a 64-byte file", argv[0]);
    /* Monocypher's secret key ends with the public key. */
    memcpy(key.public_key, secret_key + 32, sizeof(key.public_key));
    starstruck_boot_key_id(key.public_key, key.key_id);
    memcpy(m.key_id, key.key_id, sizeof(m.key_id));

    size = starstruck_boot_manifest_write(&m, out, sizeof(out));
    if (size == 0) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("no images given", NULL);
    }
    crypto_ed25519_sign(out + size - STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE,
                        secret_key, out,
                        size - STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE);
    crypto_wipe(secret_key, sizeof(secret_key));

    if (starstruck_boot_verify_manifest(out, size, &key, 1, 0u, &check,
                                        &detail) != STARSTRUCK_BOOT_VERIFY_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: structure error %d\n",
                      (int)detail);
        return fail("the manifest did not pass the loader's own check", NULL);
    }
    if (write_new_file(argv[1], out, size, 0644, 0) != 0)
        return fail("cannot write manifest", argv[1]);
    return 0;
}

static int cmd_verify(int argc, char **argv)
{
    struct starstruck_boot_key key;
    struct starstruck_boot_manifest m;
    enum starstruck_boot_manifest_result detail;
    enum starstruck_boot_verify_result result;
    uint8_t *data = NULL;
    size_t size = 0;
    uint64_t minimum = 0;

    if (argc != 2 && !(argc == 4 && strcmp(argv[2], "--minimum-svn") == 0))
        return fail("usage: verify PUBLIC MANIFEST [--minimum-svn N]", NULL);
    if (argc == 4 && parse_u64(argv[3], UINT32_MAX, &minimum) != 0)
        return fail("bad --minimum-svn", argv[3]);
    if (read_exact(argv[0], key.public_key, sizeof(key.public_key)) != 0)
        return fail("public key must be a 32-byte file", argv[0]);
    starstruck_boot_key_id(key.public_key, key.key_id);
    if (read_file(argv[1], &data, &size, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE) != 0)
        return fail("cannot read manifest (or too large)", argv[1]);
    result = starstruck_boot_verify_manifest(data, size, &key, 1,
                                             (uint32_t)minimum, &m, &detail);
    free(data);
    if (result != STARSTRUCK_BOOT_VERIFY_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: verify failed: result %d, structure %d\n",
                      (int)result, (int)detail);
        return 1;
    }
    (void)printf("verified: svn %u, release %llu, %u image(s)\n",
                 (unsigned)m.security_version,
                 (unsigned long long)m.release_id, (unsigned)m.entry_count);
    return 0;
}

/* ---- Update bundles ---- */

#define UPDATE_MANIFEST_FILE "update.manifest"
#define COPY_CHUNK 65536u

/*
 * Streams `from` into a new file `to` (if to != NULL), hashing what is
 * written. Fails if the file is larger than the update limit.
 */
static int copy_and_hash(const char *from, const char *to, uint64_t *size,
                         uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE])
{
    static uint8_t buffer[COPY_CHUNK];
    crypto_sha512_ctx ctx;
    FILE *in = fopen(from, "rb");
    int out = -1;
    uint64_t total = 0;
    size_t n;
    int rc = 0;

    if (in == NULL)
        return -1;
    if (to != NULL) {
        out = open(to, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (out < 0) {
            (void)fclose(in);
            return -1;
        }
    }
    crypto_sha512_init(&ctx);
    while ((n = fread(buffer, 1, sizeof(buffer), in)) > 0) {
        size_t done = 0;

        total += n;
        if (total > STARSTRUCK_UPDATE_MANIFEST_MAX_FILE_SIZE) {
            rc = -1;
            break;
        }
        crypto_sha512_update(&ctx, buffer, n);
        while (out >= 0 && done < n) {
            ssize_t w = write(out, buffer + done, n - done);
            if (w <= 0) {
                rc = -1;
                break;
            }
            done += (size_t)w;
        }
        if (rc != 0)
            break;
    }
    if (ferror(in))
        rc = -1;
    (void)fclose(in);
    if (out >= 0 && close(out) != 0)
        rc = -1;
    crypto_sha512_final(&ctx, hash);
    *size = total;
    return rc;
}

/* Same rule as the checker: [a-z0-9._-], 1..79 chars, no leading '.'. */
static int bundle_name_ok(const char *name)
{
    size_t len = strlen(name);
    size_t i;

    if (len == 0u || len >= STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE || name[0] == '.')
        return 0;
    for (i = 0; i < len; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '_' || c == '-'))
            return 0;
    }
    return strcmp(name, UPDATE_MANIFEST_FILE) != 0;
}

static int join_path(char *out, size_t capacity, const char *dir, const char *name)
{
    int n = snprintf(out, capacity, "%s/%s", dir, name);
    return (n < 0 || (size_t)n >= capacity) ? -1 : 0;
}

static const char *update_result_name(enum starstruck_update_manifest_result r)
{
    switch (r) {
    case STARSTRUCK_UPDATE_MANIFEST_OK: return "ok";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_UNKNOWN_KEY: return "signed by a key that is not trusted";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_SIGNATURE: return "signature does not match";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_CLOCK_UNKNOWN: return "clock unknown (use --now or --allow-stale)";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_EXPIRED: return "expired";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_YET_VALID: return "issued in the future";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_ROLLBACK: return "security version below the minimum";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_NOT_NEWER: return "not newer than what is installed";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_UPGRADE_PATH: return "installed release too old to upgrade from";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_SLOT_LAYOUT: return "needs a newer slot layout";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH: return "a file differs from the manifest";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST: return "boot manifest does not match the update";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_MISSING_FILE: return "a required file is missing";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS: return "definitions file does not match the update";
    case STARSTRUCK_UPDATE_MANIFEST_ERR_KIND: return "unknown bundle kind";
    default: return "malformed manifest";
    }
}

static const char *key_list_result_name(enum starstruck_key_list_result r);

/* Checks every listed file in dir, then the boot manifest. */
static enum starstruck_update_manifest_result check_bundle_files(
    const char *dir, const struct starstruck_update_manifest *m,
    const struct starstruck_update_context *context, const char **bad_name)
{
    char path[4096];
    uint8_t hash[STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE];
    const struct starstruck_update_manifest_entry *bm_entry;
    uint8_t *data = NULL;
    size_t data_size = 0;
    enum starstruck_update_manifest_result r;
    uint32_t i;

    for (i = 0; i < m->entry_count; ++i) {
        uint64_t size = 0;

        *bad_name = m->entries[i].name;
        if (join_path(path, sizeof(path), dir, m->entries[i].name) != 0 ||
            copy_and_hash(path, NULL, &size, hash) != 0)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_FILE_MISMATCH;
        r = starstruck_update_manifest_check_file(&m->entries[i], size, hash);
        if (r != STARSTRUCK_UPDATE_MANIFEST_OK)
            return r;
    }
    bm_entry = starstruck_update_manifest_find(m, STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST);
    if (bm_entry != NULL) {
        *bad_name = bm_entry->name;
        if (join_path(path, sizeof(path), dir, bm_entry->name) != 0 ||
            read_file(path, &data, &data_size, STARSTRUCK_BOOT_MANIFEST_MAX_SIZE) != 0)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_BOOT_MANIFEST;
        r = starstruck_update_manifest_check_boot_manifest(m, data, data_size, context);
        free(data);
        data = NULL;
        if (r != STARSTRUCK_UPDATE_MANIFEST_OK)
            return r;
    }
    bm_entry = starstruck_update_manifest_find(m, STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS);
    if (bm_entry != NULL) {
        *bad_name = bm_entry->name;
        if (join_path(path, sizeof(path), dir, bm_entry->name) != 0 ||
            read_file(path, &data, &data_size,
                      (size_t)STARSTRUCK_UPDATE_DEFINITIONS_MAX_SIZE) != 0)
            return STARSTRUCK_UPDATE_MANIFEST_ERR_DEFINITIONS;
        r = starstruck_update_manifest_check_definitions(m, data, data_size, NULL);
        free(data);
        if (r != STARSTRUCK_UPDATE_MANIFEST_OK)
            return r;
    }
    *bad_name = NULL;
    return STARSTRUCK_UPDATE_MANIFEST_OK;
}

static int add_bundle_file(struct starstruck_update_manifest *m, const char *dir,
                           uint32_t role, const char *name, const char *source)
{
    struct starstruck_update_manifest_entry *e;
    char path[4096];
    uint32_t i;

    if (m->entry_count >= STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES)
        return fail("too many files (at most 8)", NULL);
    if (!bundle_name_ok(name))
        return fail("bad bundle name (use a-z 0-9 . _ -, not starting with '.')", name);
    for (i = 0; i < m->entry_count; ++i)
        if (strcmp(m->entries[i].name, name) == 0)
            return fail("name used twice", name);
    e = &m->entries[m->entry_count];
    memset(e, 0, sizeof(*e));
    e->role = role;
    memcpy(e->name, name, strlen(name));
    if (join_path(path, sizeof(path), dir, name) != 0 ||
        copy_and_hash(source, path, &e->file_size, e->sha512) != 0)
        return fail("cannot copy file (missing, unreadable or over 1 GiB)", source);
    if (e->file_size == 0u)
        return fail("empty file", source);
    ++m->entry_count;
    return 0;
}

static int cmd_pack_update(int argc, char **argv)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest check;
    struct starstruck_update_context context;
    struct starstruck_boot_key key;
    enum starstruck_update_manifest_result r;
    const char *boot_manifest = NULL;
    const char *kernel = NULL;
    const char *initrd = NULL;
    const char *definitions = NULL;
    const char *system_names[STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES];
    const char *system_files[STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES];
    const char *bad_name = NULL;
    size_t system_count = 0;
    uint8_t secret_key[64];
    uint8_t out[STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE];
    char path[4096];
    uint64_t value;
    uint64_t days = 30;
    size_t size;
    size_t k;
    int have_svn = 0, have_release = 0, have_from = 0, have_issued = 0;
    int i;

    if (argc < 2)
        return fail("usage: pack-update SECRET OUT_DIR --svn N --release N --from N "
                    "--boot-manifest FILE --kernel FILE [--initrd FILE] "
                    "[--system NAME FILE ...] [--definitions FILE] [--days D] [--issued T] "
                    "[--layout N]", NULL);
    memset(&m, 0, sizeof(m));
    m.slot_layout_version = 1;
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (strcmp(opt, "--system") == 0 && i + 2 < argc) {
            if (system_count >= STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES)
                return fail("too many files (at most 8)", NULL);
            system_names[system_count] = argv[i + 1];
            system_files[system_count] = argv[i + 2];
            ++system_count;
            i += 2;
            continue;
        }
        if (i + 1 >= argc)
            return fail("unknown or incomplete option", opt);
        ++i;
        if (strcmp(opt, "--boot-manifest") == 0) {
            boot_manifest = argv[i];
        } else if (strcmp(opt, "--kernel") == 0) {
            kernel = argv[i];
        } else if (strcmp(opt, "--initrd") == 0) {
            initrd = argv[i];
        } else if (strcmp(opt, "--definitions") == 0) {
            definitions = argv[i];
        } else if (parse_u64(argv[i], UINT64_MAX, &value) != 0) {
            return fail("bad number", argv[i]);
        } else if (strcmp(opt, "--svn") == 0 && value <= UINT32_MAX) {
            m.security_version = (uint32_t)value;
            have_svn = 1;
        } else if (strcmp(opt, "--release") == 0) {
            m.release_id = value;
            have_release = 1;
        } else if (strcmp(opt, "--from") == 0) {
            m.minimum_from_release = value;
            have_from = 1;
        } else if (strcmp(opt, "--days") == 0 && value >= 1u && value <= 366u) {
            days = value;
        } else if (strcmp(opt, "--issued") == 0 && value != 0u) {
            m.issued_at = value;
            have_issued = 1;
        } else if (strcmp(opt, "--layout") == 0 && value <= UINT16_MAX) {
            m.slot_layout_version = (uint16_t)value;
        } else {
            return fail("unknown option or value out of range", opt);
        }
    }
    if (!have_svn || !have_release || !have_from)
        return fail("--svn, --release and --from are required", NULL);
    if (m.minimum_from_release >= m.release_id)
        return fail("--from must be lower than --release", NULL);
    if (boot_manifest == NULL || kernel == NULL)
        return fail("--boot-manifest and --kernel are required", NULL);
    if (!have_issued)
        m.issued_at = (uint64_t)time(NULL);
    m.expires_at = m.issued_at + days * UINT64_C(86400);

    if (read_exact(argv[0], secret_key, sizeof(secret_key)) != 0)
        return fail("secret key must be a 64-byte file", argv[0]);
    memcpy(key.public_key, secret_key + 32, sizeof(key.public_key));
    starstruck_boot_key_id(key.public_key, key.key_id);
    memcpy(m.key_id, key.key_id, sizeof(m.key_id));

    if (mkdir(argv[1], 0755) != 0) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("cannot create output folder (it must not exist yet)", argv[1]);
    }
    if (add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_BOOT_MANIFEST,
                        "boot.manifest", boot_manifest) != 0 ||
        add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_KERNEL,
                        "kernel.elf", kernel) != 0 ||
        (initrd != NULL &&
         add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_INITRD,
                         "initrd.img", initrd) != 0) ||
        (definitions != NULL &&
         add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
                         STARSTRUCK_UPDATE_DEFINITIONS_NAME, definitions) != 0)) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return 1;
    }
    for (k = 0; k < system_count; ++k) {
        if (add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_SYSTEM,
                            system_names[k], system_files[k]) != 0) {
            crypto_wipe(secret_key, sizeof(secret_key));
            return 1;
        }
    }

    size = starstruck_update_manifest_write(&m, out, sizeof(out));
    if (size == 0u) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("cannot build manifest", NULL);
    }
    crypto_ed25519_sign(out + size - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE, secret_key,
                        out, size - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE);
    crypto_wipe(secret_key, sizeof(secret_key));

    /* Check the result exactly as an eligible machine would see it. */
    memset(&context, 0, sizeof(context));
    context.keys = &key;
    context.key_count = 1;
    context.minimum_svn = 0;
    context.installed_release_id = m.minimum_from_release;
    context.slot_layout_version = m.slot_layout_version;
    context.allow_stale = 1;
    r = starstruck_update_manifest_verify(out, size, &context, &check);
    if (r == STARSTRUCK_UPDATE_MANIFEST_OK)
        r = check_bundle_files(argv[1], &check, &context, &bad_name);
    if (r != STARSTRUCK_UPDATE_MANIFEST_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: %s%s%s\n", update_result_name(r),
                      bad_name != NULL ? ": " : "", bad_name != NULL ? bad_name : "");
        return fail("the bundle did not pass the updater's own check; nothing signed was written",
                    argv[1]);
    }
    if (join_path(path, sizeof(path), argv[1], UPDATE_MANIFEST_FILE) != 0 ||
        write_new_file(path, out, size, 0644, 1) != 0)
        return fail("cannot write update.manifest", argv[1]);
    (void)printf("packed: release %llu, svn %u, %u file(s), expires %llu\n",
                 (unsigned long long)m.release_id, (unsigned)m.security_version,
                 (unsigned)m.entry_count, (unsigned long long)m.expires_at);
    return 0;
}

static int cmd_verify_update(int argc, char **argv)
{
    struct starstruck_boot_key key;
    struct starstruck_update_context context;
    struct starstruck_update_manifest m;
    enum starstruck_update_manifest_result r;
    const char *bad_name = NULL;
    uint8_t *data = NULL;
    size_t size = 0;
    char path[4096];
    uint64_t value;
    int have_now = 0;
    int i;
    const char *key_list_path = NULL;
    uint64_t minimum_sequence = 0;
    struct starstruck_boot_key list_keys[STARSTRUCK_KEY_LIST_MAX_KEYS];

    if (argc < 2)
        return fail("usage: verify-update PUBLIC DIR [--installed N] [--minimum-svn N] "
                    "[--layout N] [--definitions N] [--key-list LIST [--minimum-sequence N]] "
                    "[--now T | --allow-stale]", NULL);
    memset(&context, 0, sizeof(context));
    context.slot_layout_version = 1;
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (strcmp(opt, "--allow-stale") == 0) {
            context.allow_stale = 1;
            continue;
        }
        if (strcmp(opt, "--key-list") == 0 && i + 1 < argc) {
            key_list_path = argv[++i];
            continue;
        }
        if (i + 1 >= argc || parse_u64(argv[i + 1], UINT64_MAX, &value) != 0)
            return fail("unknown option or bad number", opt);
        ++i;
        if (strcmp(opt, "--minimum-sequence") == 0) {
            minimum_sequence = value;
        } else if (strcmp(opt, "--installed") == 0) {
            context.installed_release_id = value;
        } else if (strcmp(opt, "--minimum-svn") == 0 && value <= UINT32_MAX) {
            context.minimum_svn = (uint32_t)value;
        } else if (strcmp(opt, "--layout") == 0 && value <= UINT16_MAX) {
            context.slot_layout_version = (uint16_t)value;
        } else if (strcmp(opt, "--definitions") == 0) {
            context.installed_definitions_version = value;
        } else if (strcmp(opt, "--now") == 0) {
            context.now = value;
            have_now = 1;
        } else {
            return fail("unknown option or value out of range", opt);
        }
    }
    if (!have_now && !context.allow_stale)
        context.now = (uint64_t)time(NULL);
    if (read_exact(argv[0], key.public_key, sizeof(key.public_key)) != 0)
        return fail("public key must be a 32-byte file", argv[0]);
    starstruck_boot_key_id(key.public_key, key.key_id);
    context.keys = &key;
    context.key_count = 1;

    if (join_path(path, sizeof(path), argv[1], UPDATE_MANIFEST_FILE) != 0 ||
        read_file(path, &data, &size, STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE) != 0)
        return fail("cannot read update.manifest (or too large)", argv[1]);
    if (key_list_path != NULL) {
        /* PUBLIC is the root; the signer must be in the list for this kind. */
        struct starstruck_key_list list;
        struct starstruck_key_list_policy policy;
        struct starstruck_update_manifest peek;
        enum starstruck_key_list_result kr;
        uint8_t *list_data = NULL;
        size_t list_size = 0;
        uint32_t use;

        if (read_file(key_list_path, &list_data, &list_size, STARSTRUCK_KEY_LIST_MAX_SIZE) != 0) {
            free(data);
            return fail("cannot read the key list (or too large)", key_list_path);
        }
        memset(&policy, 0, sizeof(policy));
        policy.roots = &key;
        policy.root_count = 1;
        policy.minimum_sequence = minimum_sequence;
        policy.check_time = !context.allow_stale;
        policy.now = context.now;
        kr = starstruck_key_list_verify(list_data, list_size, &policy, &list);
        free(list_data);
        if (kr != STARSTRUCK_KEY_LIST_OK) {
            free(data);
            (void)fprintf(stderr, "starstruck-boot-sign: key list refused: %s (result %d)\n",
                          key_list_result_name(kr), (int)kr);
            return 1;
        }
        use = STARSTRUCK_KEY_USE_UPDATE;
        if (starstruck_update_manifest_parse(data, size, &peek) == STARSTRUCK_UPDATE_MANIFEST_OK &&
            peek.bundle_kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS)
            use = STARSTRUCK_KEY_USE_DEFINITIONS;
        context.key_count = starstruck_key_list_keys_for(&list, use, policy.check_time,
                                                         context.now, list_keys,
                                                         STARSTRUCK_KEY_LIST_MAX_KEYS);
        context.keys = list_keys;
    }
    r = starstruck_update_manifest_verify(data, size, &context, &m);
    free(data);
    if (r == STARSTRUCK_UPDATE_MANIFEST_OK)
        r = check_bundle_files(argv[1], &m, &context, &bad_name);
    if (r != STARSTRUCK_UPDATE_MANIFEST_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: update refused: %s%s%s (result %d)\n",
                      update_result_name(r), bad_name != NULL ? ": " : "",
                      bad_name != NULL ? bad_name : "", (int)r);
        return 1;
    }
    if (m.bundle_kind == STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS)
        (void)printf("verified definitions update: version %llu\n",
                     (unsigned long long)m.release_id);
    else
        (void)printf("verified update: release %llu, svn %u, %u file(s)\n",
                     (unsigned long long)m.release_id, (unsigned)m.security_version,
                     (unsigned)m.entry_count);
    return 0;
}

static int cmd_pack_definitions(int argc, char **argv)
{
    struct starstruck_update_manifest m;
    struct starstruck_update_manifest check;
    struct starstruck_update_context context;
    struct starstruck_boot_key key;
    enum starstruck_update_manifest_result r;
    const char *definitions = NULL;
    const char *bad_name = NULL;
    uint8_t secret_key[64];
    uint8_t header[STARSTRUCK_UPDATE_DEFINITIONS_HEADER_SIZE];
    uint8_t out[STARSTRUCK_UPDATE_MANIFEST_MAX_SIZE];
    char path[4096];
    uint64_t value;
    uint64_t days = 30;
    size_t size;
    int have_issued = 0;
    int i;
    unsigned int b;
    FILE *in;

    if (argc < 2)
        return fail("usage: pack-definitions SECRET OUT_DIR --definitions FILE "
                    "[--days D] [--issued T]", NULL);
    memset(&m, 0, sizeof(m));
    m.bundle_kind = STARSTRUCK_UPDATE_BUNDLE_DEFINITIONS;
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (i + 1 >= argc)
            return fail("unknown or incomplete option", opt);
        ++i;
        if (strcmp(opt, "--definitions") == 0) {
            definitions = argv[i];
        } else if (parse_u64(argv[i], UINT64_MAX, &value) != 0) {
            return fail("bad number", argv[i]);
        } else if (strcmp(opt, "--days") == 0 && value >= 1u && value <= 366u) {
            days = value;
        } else if (strcmp(opt, "--issued") == 0 && value != 0u) {
            m.issued_at = value;
            have_issued = 1;
        } else {
            return fail("unknown option or value out of range", opt);
        }
    }
    if (definitions == NULL)
        return fail("--definitions is required", NULL);
    /* The signed version comes from the file itself, so they always agree. */
    in = fopen(definitions, "rb");
    if (in == NULL || fread(header, 1, sizeof(header), in) != sizeof(header)) {
        if (in != NULL)
            (void)fclose(in);
        return fail("cannot read the definitions header", definitions);
    }
    (void)fclose(in);
    if (memcmp(header, "SSWD", 4) != 0)
        return fail("not a WRAITH definitions file (no SSWD header)", definitions);
    for (b = 0; b < 8u; ++b)
        m.release_id |= (uint64_t)header[8 + b] << (8u * b);
    if (m.release_id == 0u)
        return fail("definitions version in the file is 0", definitions);
    if (!have_issued)
        m.issued_at = (uint64_t)time(NULL);
    m.expires_at = m.issued_at + days * UINT64_C(86400);

    if (read_exact(argv[0], secret_key, sizeof(secret_key)) != 0)
        return fail("secret key must be a 64-byte file", argv[0]);
    memcpy(key.public_key, secret_key + 32, sizeof(key.public_key));
    starstruck_boot_key_id(key.public_key, key.key_id);
    memcpy(m.key_id, key.key_id, sizeof(m.key_id));

    if (mkdir(argv[1], 0755) != 0) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("cannot create output folder (it must not exist yet)", argv[1]);
    }
    if (add_bundle_file(&m, argv[1], STARSTRUCK_UPDATE_FILE_WRAITH_DEFINITIONS,
                        STARSTRUCK_UPDATE_DEFINITIONS_NAME, definitions) != 0) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return 1;
    }
    size = starstruck_update_manifest_write(&m, out, sizeof(out));
    if (size == 0u) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("cannot build manifest", NULL);
    }
    crypto_ed25519_sign(out + size - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE, secret_key,
                        out, size - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE);
    crypto_wipe(secret_key, sizeof(secret_key));

    memset(&context, 0, sizeof(context));
    context.keys = &key;
    context.key_count = 1;
    context.installed_definitions_version = m.release_id - 1u;
    context.allow_stale = 1;
    r = starstruck_update_manifest_verify(out, size, &context, &check);
    if (r == STARSTRUCK_UPDATE_MANIFEST_OK)
        r = check_bundle_files(argv[1], &check, &context, &bad_name);
    if (r != STARSTRUCK_UPDATE_MANIFEST_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: %s%s%s\n", update_result_name(r),
                      bad_name != NULL ? ": " : "", bad_name != NULL ? bad_name : "");
        return fail("the bundle did not pass the updater's own check; nothing signed was written",
                    argv[1]);
    }
    if (join_path(path, sizeof(path), argv[1], UPDATE_MANIFEST_FILE) != 0 ||
        write_new_file(path, out, size, 0644, 1) != 0)
        return fail("cannot write update.manifest", argv[1]);
    (void)printf("packed definitions: version %llu, expires %llu\n",
                 (unsigned long long)m.release_id, (unsigned long long)m.expires_at);
    return 0;
}

static const char *key_list_result_name(enum starstruck_key_list_result r)
{
    switch (r) {
    case STARSTRUCK_KEY_LIST_OK: return "ok";
    case STARSTRUCK_KEY_LIST_ERR_UNKNOWN_ROOT: return "signed by a root that is not trusted";
    case STARSTRUCK_KEY_LIST_ERR_SIGNATURE: return "signature does not match";
    case STARSTRUCK_KEY_LIST_ERR_OLDER: return "older than the newest list already accepted";
    case STARSTRUCK_KEY_LIST_ERR_CLOCK_UNKNOWN: return "clock unknown (use --now or --no-time)";
    case STARSTRUCK_KEY_LIST_ERR_EXPIRED: return "expired";
    case STARSTRUCK_KEY_LIST_ERR_NOT_YET_VALID: return "issued in the future";
    case STARSTRUCK_KEY_LIST_ERR_ROOT_LISTED: return "the root key is listed as a release key";
    case STARSTRUCK_KEY_LIST_ERR_DUPLICATE: return "a key is listed twice";
    default: return "malformed key list";
    }
}

/* "boot,update,definitions" -> STARSTRUCK_KEY_USE_* bits; 0 if bad. */
static uint32_t parse_uses(const char *text)
{
    uint32_t uses = 0;
    const char *p = text;

    while (*p != '\0') {
        size_t len = strcspn(p, ",");
        uint32_t bit = 0;

        if (len == 4 && strncmp(p, "boot", 4) == 0)
            bit = STARSTRUCK_KEY_USE_BOOT;
        else if (len == 6 && strncmp(p, "update", 6) == 0)
            bit = STARSTRUCK_KEY_USE_UPDATE;
        else if (len == 11 && strncmp(p, "definitions", 11) == 0)
            bit = STARSTRUCK_KEY_USE_DEFINITIONS;
        if (bit == 0u || (uses & bit) != 0u)
            return 0;
        uses |= bit;
        p += len;
        if (*p == ',') {
            ++p;
            if (*p == '\0')
                return 0;
        }
    }
    return uses;
}

static void print_uses(uint32_t uses)
{
    const char *sep = "";

    if (uses & STARSTRUCK_KEY_USE_BOOT) { (void)printf("%sboot", sep); sep = ","; }
    if (uses & STARSTRUCK_KEY_USE_UPDATE) { (void)printf("%supdate", sep); sep = ","; }
    if (uses & STARSTRUCK_KEY_USE_DEFINITIONS) { (void)printf("%sdefinitions", sep); }
}

static int cmd_key_list(int argc, char **argv)
{
    struct starstruck_key_list l;
    struct starstruck_key_list check;
    struct starstruck_key_list_policy policy;
    struct starstruck_boot_key root;
    enum starstruck_key_list_result r;
    const char *key_files[STARSTRUCK_KEY_LIST_MAX_KEYS];
    uint32_t key_uses[STARSTRUCK_KEY_LIST_MAX_KEYS];
    uint64_t key_days[STARSTRUCK_KEY_LIST_MAX_KEYS];
    uint32_t key_count = 0;
    uint8_t secret_key[64];
    uint8_t out[STARSTRUCK_KEY_LIST_MAX_SIZE];
    uint64_t value;
    uint64_t days = 90;
    size_t size;
    uint32_t k;
    int have_sequence = 0, have_issued = 0;
    int i;

    if (argc < 2)
        return fail("usage: key-list ROOT_SECRET OUT --sequence N --key PUBLIC USES DAYS ... "
                    "[--days D] [--issued T]", NULL);
    memset(&l, 0, sizeof(l));
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (strcmp(opt, "--key") == 0 && i + 3 < argc) {
            if (key_count >= STARSTRUCK_KEY_LIST_MAX_KEYS)
                return fail("too many keys (at most 16)", NULL);
            key_files[key_count] = argv[i + 1];
            key_uses[key_count] = parse_uses(argv[i + 2]);
            if (key_uses[key_count] == 0u)
                return fail("bad uses (boot, update, definitions, comma-separated)", argv[i + 2]);
            if (parse_u64(argv[i + 3], 3660u, &key_days[key_count]) != 0 ||
                key_days[key_count] == 0u)
                return fail("bad key days (1 to 3660)", argv[i + 3]);
            ++key_count;
            i += 3;
            continue;
        }
        if (i + 1 >= argc || parse_u64(argv[i + 1], UINT64_MAX, &value) != 0)
            return fail("unknown option or bad number", opt);
        ++i;
        if (strcmp(opt, "--sequence") == 0 && value != 0u) {
            l.sequence = value;
            have_sequence = 1;
        } else if (strcmp(opt, "--days") == 0 && value >= 1u && value <= 3660u) {
            days = value;
        } else if (strcmp(opt, "--issued") == 0 && value != 0u) {
            l.issued_at = value;
            have_issued = 1;
        } else {
            return fail("unknown option or value out of range", opt);
        }
    }
    if (!have_sequence)
        return fail("--sequence (1 or more) is required", NULL);
    if (key_count == 0u)
        return fail("at least one --key is required", NULL);
    if (!have_issued)
        l.issued_at = (uint64_t)time(NULL);
    l.expires_at = l.issued_at + days * UINT64_C(86400);

    for (k = 0; k < key_count; ++k) {
        struct starstruck_key_list_entry *e = &l.keys[k];

        if (read_exact(key_files[k], e->public_key, sizeof(e->public_key)) != 0)
            return fail("public key must be a 32-byte file", key_files[k]);
        e->usage = key_uses[k];
        e->not_before = l.issued_at;
        e->not_after = l.issued_at + key_days[k] * UINT64_C(86400);
    }
    l.key_count = key_count;

    if (read_exact(argv[0], secret_key, sizeof(secret_key)) != 0)
        return fail("root secret key must be a 64-byte file", argv[0]);
    memcpy(root.public_key, secret_key + 32, sizeof(root.public_key));
    starstruck_boot_key_id(root.public_key, root.key_id);
    memcpy(l.root_key_id, root.key_id, sizeof(l.root_key_id));

    size = starstruck_key_list_write(&l, out, sizeof(out));
    if (size == 0u) {
        crypto_wipe(secret_key, sizeof(secret_key));
        return fail("cannot build key list", NULL);
    }
    crypto_ed25519_sign(out + size - STARSTRUCK_KEY_LIST_SIGNATURE_SIZE, secret_key,
                        out, size - STARSTRUCK_KEY_LIST_SIGNATURE_SIZE);
    crypto_wipe(secret_key, sizeof(secret_key));

    /* Check it exactly as a machine will, without time rules. */
    memset(&policy, 0, sizeof(policy));
    policy.roots = &root;
    policy.root_count = 1;
    r = starstruck_key_list_verify(out, size, &policy, &check);
    if (r != STARSTRUCK_KEY_LIST_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: %s\n", key_list_result_name(r));
        return fail("the list did not pass the machine's own check; nothing was written", NULL);
    }
    if (write_new_file(argv[1], out, size, 0644, 1) != 0)
        return fail("cannot write the key list (it must not exist yet)", argv[1]);
    (void)printf("key list: sequence %llu, %u key(s), expires %llu\n",
                 (unsigned long long)l.sequence, (unsigned)l.key_count,
                 (unsigned long long)l.expires_at);
    return 0;
}

static int cmd_verify_key_list(int argc, char **argv)
{
    struct starstruck_key_list l;
    struct starstruck_key_list_policy policy;
    struct starstruck_boot_key root;
    enum starstruck_key_list_result r;
    uint8_t *data = NULL;
    size_t size = 0;
    uint64_t value;
    int have_now = 0;
    uint32_t k;
    int i;

    if (argc < 2)
        return fail("usage: verify-key-list ROOT_PUBLIC LIST [--minimum-sequence N] "
                    "[--now T | --no-time]", NULL);
    memset(&policy, 0, sizeof(policy));
    policy.check_time = 1;
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (strcmp(opt, "--no-time") == 0) {
            policy.check_time = 0;
            continue;
        }
        if (i + 1 >= argc || parse_u64(argv[i + 1], UINT64_MAX, &value) != 0)
            return fail("unknown option or bad number", opt);
        ++i;
        if (strcmp(opt, "--minimum-sequence") == 0) {
            policy.minimum_sequence = value;
        } else if (strcmp(opt, "--now") == 0) {
            policy.now = value;
            have_now = 1;
        } else {
            return fail("unknown option or value out of range", opt);
        }
    }
    if (policy.check_time && !have_now)
        policy.now = (uint64_t)time(NULL);
    if (read_exact(argv[0], root.public_key, sizeof(root.public_key)) != 0)
        return fail("root public key must be a 32-byte file", argv[0]);
    starstruck_boot_key_id(root.public_key, root.key_id);
    policy.roots = &root;
    policy.root_count = 1;
    if (read_file(argv[1], &data, &size, STARSTRUCK_KEY_LIST_MAX_SIZE) != 0)
        return fail("cannot read the key list (or too large)", argv[1]);
    r = starstruck_key_list_verify(data, size, &policy, &l);
    free(data);
    if (r != STARSTRUCK_KEY_LIST_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: key list refused: %s (result %d)\n",
                      key_list_result_name(r), (int)r);
        return 1;
    }
    (void)printf("verified key list: sequence %llu, expires %llu, %u key(s)\n",
                 (unsigned long long)l.sequence, (unsigned long long)l.expires_at,
                 (unsigned)l.key_count);
    for (k = 0; k < l.key_count; ++k) {
        unsigned int b;

        (void)printf("  key ");
        for (b = 0; b < STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE; ++b)
            (void)printf("%02x", l.keys[k].key_id[b]);
        (void)printf(" uses ");
        print_uses(l.keys[k].usage);
        (void)printf(" from %llu until %llu\n", (unsigned long long)l.keys[k].not_before,
                     (unsigned long long)l.keys[k].not_after);
    }
    return 0;
}

static const char *rotation_result_name(enum starstruck_root_rotation_result r)
{
    switch (r) {
    case STARSTRUCK_ROOT_ROTATION_OK: return "ok";
    case STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT: return "it replaces a root this machine does not use";
    case STARSTRUCK_ROOT_ROTATION_ERR_OLDER: return "not newer than the last rotation";
    case STARSTRUCK_ROOT_ROTATION_ERR_OLD_SIGNATURE: return "the current root did not sign it";
    case STARSTRUCK_ROOT_ROTATION_ERR_NEW_SIGNATURE: return "the new root did not sign it";
    case STARSTRUCK_ROOT_ROTATION_ERR_SAME_KEY: return "the new root is the same as the old one";
    case STARSTRUCK_ROOT_ROTATION_ERR_NUMBER_ZERO: return "rotation number is 0";
    default: return "malformed rotation record";
    }
}

static int cmd_rotate_root(int argc, char **argv)
{
    uint8_t old_secret[64];
    uint8_t new_secret[64];
    uint8_t out[STARSTRUCK_ROOT_ROTATION_SIZE];
    struct starstruck_boot_key old_root;
    struct starstruck_root_rotation check;
    enum starstruck_root_rotation_result r;
    uint64_t number = 0;
    uint64_t issued = 0;
    uint64_t value;
    int i;

    if (argc < 3)
        return fail("usage: rotate-root OLD_SECRET NEW_SECRET OUT --number N [--issued T]", NULL);
    for (i = 3; i < argc; ++i) {
        const char *opt = argv[i];

        if (i + 1 >= argc || parse_u64(argv[i + 1], UINT64_MAX, &value) != 0)
            return fail("unknown option or bad number", opt);
        ++i;
        if (strcmp(opt, "--number") == 0 && value != 0u)
            number = value;
        else if (strcmp(opt, "--issued") == 0 && value != 0u)
            issued = value;
        else
            return fail("unknown option or value out of range", opt);
    }
    if (number == 0u)
        return fail("--number (1 or more) is required", NULL);
    if (issued == 0u)
        issued = (uint64_t)time(NULL);
    if (read_exact(argv[0], old_secret, sizeof(old_secret)) != 0)
        return fail("old root secret key must be a 64-byte file", argv[0]);
    if (read_exact(argv[1], new_secret, sizeof(new_secret)) != 0) {
        crypto_wipe(old_secret, sizeof(old_secret));
        return fail("new root secret key must be a 64-byte file", argv[1]);
    }
    memcpy(old_root.public_key, old_secret + 32, sizeof(old_root.public_key));
    starstruck_boot_key_id(old_root.public_key, old_root.key_id);
    starstruck_root_rotation_write(number, issued, old_secret, new_secret, out);
    crypto_wipe(old_secret, sizeof(old_secret));
    crypto_wipe(new_secret, sizeof(new_secret));

    r = starstruck_root_rotation_verify(out, sizeof(out), &old_root, number - 1u, &check);
    if (r != STARSTRUCK_ROOT_ROTATION_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: %s\n", rotation_result_name(r));
        return fail("the record did not pass the machine's own check; nothing was written", NULL);
    }
    if (write_new_file(argv[2], out, sizeof(out), 0644, 1) != 0)
        return fail("cannot write the rotation record (it must not exist yet)", argv[2]);
    (void)printf("root rotation %llu written\n", (unsigned long long)number);
    return 0;
}

static int cmd_verify_root_rotation(int argc, char **argv)
{
    struct starstruck_boot_key current;
    struct starstruck_root_rotation rot;
    enum starstruck_root_rotation_result r;
    const char *write_new = NULL;
    uint8_t *data = NULL;
    size_t size = 0;
    uint64_t stored = 0;
    uint64_t value;
    unsigned int b;
    int i;

    if (argc < 2)
        return fail("usage: verify-root-rotation CURRENT_ROOT_PUBLIC RECORD [--stored-number N] "
                    "[--write-new-public FILE]", NULL);
    for (i = 2; i < argc; ++i) {
        const char *opt = argv[i];

        if (strcmp(opt, "--write-new-public") == 0 && i + 1 < argc) {
            write_new = argv[++i];
            continue;
        }
        if (i + 1 >= argc || parse_u64(argv[i + 1], UINT64_MAX, &value) != 0)
            return fail("unknown option or bad number", opt);
        ++i;
        if (strcmp(opt, "--stored-number") == 0)
            stored = value;
        else
            return fail("unknown option or value out of range", opt);
    }
    if (read_exact(argv[0], current.public_key, sizeof(current.public_key)) != 0)
        return fail("current root public key must be a 32-byte file", argv[0]);
    starstruck_boot_key_id(current.public_key, current.key_id);
    if (read_file(argv[1], &data, &size, STARSTRUCK_ROOT_ROTATION_SIZE + 1u) != 0)
        return fail("cannot read the rotation record", argv[1]);
    r = starstruck_root_rotation_verify(data, size, &current, stored, &rot);
    free(data);
    if (r != STARSTRUCK_ROOT_ROTATION_OK) {
        (void)fprintf(stderr, "starstruck-boot-sign: rotation refused: %s (result %d)\n",
                      rotation_result_name(r), (int)r);
        return 1;
    }
    if (write_new != NULL &&
        write_new_file(write_new, rot.new_root.public_key, sizeof(rot.new_root.public_key),
                       0644, 1) != 0)
        return fail("cannot write the new public key (it must not exist yet)", write_new);
    (void)printf("verified root rotation %llu: new root ", (unsigned long long)rot.number);
    for (b = 0; b < STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE; ++b)
        (void)printf("%02x", rot.new_root.key_id[b]);
    (void)printf("\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return fail("usage: keygen | keys-c | sign | verify | pack-update | verify-update | "
                    "pack-definitions | key-list | verify-key-list | rotate-root | "
                    "verify-root-rotation "
                    "(see source header)", NULL);
    if (strcmp(argv[1], "keygen") == 0)
        return cmd_keygen(argc - 2, argv + 2);
    if (strcmp(argv[1], "keys-c") == 0)
        return cmd_keys_c(argc - 2, argv + 2);
    if (strcmp(argv[1], "sign") == 0)
        return cmd_sign(argc - 2, argv + 2);
    if (strcmp(argv[1], "verify") == 0)
        return cmd_verify(argc - 2, argv + 2);
    if (strcmp(argv[1], "pack-update") == 0)
        return cmd_pack_update(argc - 2, argv + 2);
    if (strcmp(argv[1], "verify-update") == 0)
        return cmd_verify_update(argc - 2, argv + 2);
    if (strcmp(argv[1], "pack-definitions") == 0)
        return cmd_pack_definitions(argc - 2, argv + 2);
    if (strcmp(argv[1], "key-list") == 0)
        return cmd_key_list(argc - 2, argv + 2);
    if (strcmp(argv[1], "verify-key-list") == 0)
        return cmd_verify_key_list(argc - 2, argv + 2);
    if (strcmp(argv[1], "rotate-root") == 0)
        return cmd_rotate_root(argc - 2, argv + 2);
    if (strcmp(argv[1], "verify-root-rotation") == 0)
        return cmd_verify_root_rotation(argc - 2, argv + 2);
    return fail("unknown command", argv[1]);
}
