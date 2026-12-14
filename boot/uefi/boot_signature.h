/*
 * Boot signature policy for the UEFI loader.
 *
 * Decides whether a kernel image that is already in memory may start, using
 * the signed boot manifest (docs/security/BOOT_MANIFEST.md) and the policy in
 * docs/security/SECURITY_DESIGN.md section 4.5:
 *
 *   - verified           -> boot
 *   - not verified, enforcement on  (Secure Boot on, or a build that
 *     requires signatures)          -> refuse this image
 *   - not verified, enforcement off -> boot, but warn "UNVERIFIED"
 *
 * Pure C: no firmware calls, so it is tested on the host. The loader reads
 * the files and the Secure Boot state, and hashes the same bytes it loads.
 */
#ifndef STARSTRUCK_BOOT_SIGNATURE_H
#define STARSTRUCK_BOOT_SIGNATURE_H

#include <stddef.h>
#include <stdint.h>

#include "boot_verify.h"

enum starstruck_boot_signature_decision {
    STARSTRUCK_BOOT_SIGNATURE_BOOT_VERIFIED = 0,
    STARSTRUCK_BOOT_SIGNATURE_BOOT_UNVERIFIED = 1,
    STARSTRUCK_BOOT_SIGNATURE_REFUSE = 2,
};

enum starstruck_boot_signature_reason {
    STARSTRUCK_BOOT_SIGNATURE_REASON_NONE = 0,
    STARSTRUCK_BOOT_SIGNATURE_REASON_NO_MANIFEST = 1,
    STARSTRUCK_BOOT_SIGNATURE_REASON_NO_KEYS = 2,
    STARSTRUCK_BOOT_SIGNATURE_REASON_FORMAT = 3,
    STARSTRUCK_BOOT_SIGNATURE_REASON_UNKNOWN_KEY = 4,
    STARSTRUCK_BOOT_SIGNATURE_REASON_SIGNATURE = 5,
    STARSTRUCK_BOOT_SIGNATURE_REASON_ROLLBACK = 6,
    STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED = 7,
    STARSTRUCK_BOOT_SIGNATURE_REASON_IMAGE = 8,
    STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT = 9,
};

struct starstruck_boot_signature_policy {
    const struct starstruck_boot_key *keys;
    size_t key_count;
    uint32_t minimum_svn;
    /* Non-zero: anything not verified is refused. */
    int enforce;
};

struct starstruck_boot_signature_result {
    enum starstruck_boot_signature_decision decision;
    enum starstruck_boot_signature_reason reason;
    /* Only meaningful when decision is BOOT_VERIFIED. */
    uint32_t security_version;
    uint64_t release_id;
    /* Structure check's reason when reason is FORMAT. */
    enum starstruck_boot_manifest_result format_error;
};

/*
 * manifest == NULL means no manifest file was found. image_path is the ESP
 * path of the image as the boot configuration names it (for example
 * "\EFI\STARSTRUCK\kernel.elf"); the manifest must list that path (letter
 * case ignored, as on FAT) and the image bytes must match that entry.
 *
 * Always fills *result. Without valid arguments the decision is REFUSE.
 */
void starstruck_boot_signature_check(
    const struct starstruck_boot_signature_policy *policy,
    const void *manifest, size_t manifest_size,
    const char *image_path,
    const void *image, size_t image_size,
    struct starstruck_boot_signature_result *result);

/* Short English text for logs and the console, never NULL. */
const char *starstruck_boot_signature_reason_text(
    enum starstruck_boot_signature_reason reason);

#endif
