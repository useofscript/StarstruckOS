#include "boot_manifest_writer.h"

#include <string.h>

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

size_t starstruck_boot_manifest_write(
    const struct starstruck_boot_manifest *manifest,
    uint8_t *out, size_t capacity)
{
    size_t total;
    unsigned int i;

    if (manifest == NULL || out == NULL || manifest->entry_count == 0u ||
        manifest->entry_count > STARSTRUCK_BOOT_MANIFEST_MAX_ENTRIES)
        return 0;
    total = STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE +
            (size_t)manifest->entry_count * STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE +
            STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE;
    if (capacity < total)
        return 0;

    memset(out, 0, total);
    put_u32(out + 0, STARSTRUCK_BOOT_MANIFEST_MAGIC);
    put_u16(out + 4, (uint16_t)manifest->version);
    put_u16(out + 6, STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE);
    put_u32(out + 8, (uint32_t)total);
    put_u16(out + 12, (uint16_t)manifest->entry_count);
    put_u16(out + 14, STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE);
    memcpy(out + 24, manifest->key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    put_u32(out + 32, manifest->security_version);
    put_u64(out + 40, manifest->release_id);
    memcpy(out + 48, manifest->build_id, STARSTRUCK_BOOT_MANIFEST_BUILD_ID_SIZE);

    for (i = 0; i < manifest->entry_count; ++i) {
        const struct starstruck_boot_manifest_entry *e = &manifest->entries[i];
        uint8_t *p = out + STARSTRUCK_BOOT_MANIFEST_HEADER_SIZE +
                     (size_t)i * STARSTRUCK_BOOT_MANIFEST_ENTRY_SIZE;

        put_u32(p, e->role);
        put_u64(p + 8, e->image_size);
        memcpy(p + 16, e->sha512, STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE);
        memcpy(p + 80, e->path, STARSTRUCK_BOOT_MANIFEST_PATH_SIZE);
    }
    memcpy(out + total - STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE,
           manifest->signature, STARSTRUCK_BOOT_MANIFEST_SIGNATURE_SIZE);
    return total;
}
