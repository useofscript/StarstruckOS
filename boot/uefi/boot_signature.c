#include "boot_signature.h"

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int same_path(const char *manifest_path, const char *image_path)
{
    size_t i;

    for (i = 0; i < STARSTRUCK_BOOT_MANIFEST_PATH_SIZE; ++i) {
        if (ascii_lower(manifest_path[i]) != ascii_lower(image_path[i]))
            return 0;
        if (manifest_path[i] == '\0')
            return 1;
    }
    return 0;
}

static enum starstruck_boot_signature_reason reason_for(
    enum starstruck_boot_verify_result verify)
{
    switch (verify) {
    case STARSTRUCK_BOOT_VERIFY_OK:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_NONE;
    case STARSTRUCK_BOOT_VERIFY_ERR_FORMAT:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_FORMAT;
    case STARSTRUCK_BOOT_VERIFY_ERR_UNKNOWN_KEY:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_UNKNOWN_KEY;
    case STARSTRUCK_BOOT_VERIFY_ERR_SIGNATURE:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_SIGNATURE;
    case STARSTRUCK_BOOT_VERIFY_ERR_ROLLBACK:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_ROLLBACK;
    case STARSTRUCK_BOOT_VERIFY_ERR_IMAGE:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_IMAGE;
    case STARSTRUCK_BOOT_VERIFY_ERR_ARGUMENT:
    default:
        return STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT;
    }
}

static void finish(const struct starstruck_boot_signature_policy *policy,
                   enum starstruck_boot_signature_reason reason,
                   struct starstruck_boot_signature_result *result)
{
    result->reason = reason;
    if (reason == STARSTRUCK_BOOT_SIGNATURE_REASON_NONE)
        result->decision = STARSTRUCK_BOOT_SIGNATURE_BOOT_VERIFIED;
    else if (policy != NULL && !policy->enforce &&
             reason != STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT)
        result->decision = STARSTRUCK_BOOT_SIGNATURE_BOOT_UNVERIFIED;
    else
        result->decision = STARSTRUCK_BOOT_SIGNATURE_REFUSE;
    if (reason != STARSTRUCK_BOOT_SIGNATURE_REASON_NONE) {
        result->security_version = 0u;
        result->release_id = 0u;
    }
}

void starstruck_boot_signature_check(
    const struct starstruck_boot_signature_policy *policy,
    const void *manifest, size_t manifest_size,
    const char *image_path,
    const void *image, size_t image_size,
    struct starstruck_boot_signature_result *result)
{
    struct starstruck_boot_manifest parsed;
    enum starstruck_boot_verify_result verify;
    const struct starstruck_boot_manifest_entry *entry = NULL;
    unsigned int i;

    if (result == NULL)
        return;
    result->security_version = 0u;
    result->release_id = 0u;
    result->format_error = STARSTRUCK_BOOT_MANIFEST_OK;

    if (policy == NULL || image_path == NULL ||
        (image == NULL && image_size != 0u) ||
        (policy->keys == NULL && policy->key_count != 0u)) {
        finish(policy, STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT, result);
        return;
    }
    if (manifest == NULL) {
        finish(policy, STARSTRUCK_BOOT_SIGNATURE_REASON_NO_MANIFEST, result);
        return;
    }
    if (policy->key_count == 0u) {
        finish(policy, STARSTRUCK_BOOT_SIGNATURE_REASON_NO_KEYS, result);
        return;
    }

    verify = starstruck_boot_verify_manifest(
        manifest, manifest_size, policy->keys, policy->key_count,
        policy->minimum_svn, &parsed, &result->format_error);
    if (verify != STARSTRUCK_BOOT_VERIFY_OK) {
        finish(policy, reason_for(verify), result);
        return;
    }

    for (i = 0; i < parsed.entry_count; ++i) {
        if (same_path(parsed.entries[i].path, image_path)) {
            entry = &parsed.entries[i];
            break;
        }
    }
    if (entry == NULL) {
        finish(policy, STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED, result);
        return;
    }

    verify = starstruck_boot_verify_image(entry, image, image_size);
    if (verify != STARSTRUCK_BOOT_VERIFY_OK) {
        finish(policy, reason_for(verify), result);
        return;
    }
    result->security_version = parsed.security_version;
    result->release_id = parsed.release_id;
    finish(policy, STARSTRUCK_BOOT_SIGNATURE_REASON_NONE, result);
}

const char *starstruck_boot_signature_reason_text(
    enum starstruck_boot_signature_reason reason)
{
    switch (reason) {
    case STARSTRUCK_BOOT_SIGNATURE_REASON_NONE:
        return "signature and hash verified";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_NO_MANIFEST:
        return "no boot manifest found";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_NO_KEYS:
        return "this loader has no trusted keys built in";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_FORMAT:
        return "boot manifest is damaged or malformed";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_UNKNOWN_KEY:
        return "boot manifest is signed with an unknown key";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_SIGNATURE:
        return "boot manifest signature is invalid";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_ROLLBACK:
        return "boot manifest is older than the minimum allowed version";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_NOT_LISTED:
        return "kernel is not listed in the boot manifest";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_IMAGE:
        return "kernel file does not match the boot manifest";
    case STARSTRUCK_BOOT_SIGNATURE_REASON_ARGUMENT:
    default:
        return "internal error in the signature check";
    }
}
