#include "update_manifest_writer.h"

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

size_t starstruck_update_manifest_write(
    const struct starstruck_update_manifest *m, uint8_t *out, size_t capacity)
{
    size_t total;
    uint32_t i;

    if (m == NULL || out == NULL || m->entry_count == 0u ||
        m->entry_count > STARSTRUCK_UPDATE_MANIFEST_MAX_ENTRIES)
        return 0;
    total = STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE +
            (size_t)m->entry_count * STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE +
            STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE;
    if (capacity < total)
        return 0;
    memset(out, 0, total);
    put_u32(out, STARSTRUCK_UPDATE_MANIFEST_MAGIC);
    put_u16(out + 4, STARSTRUCK_UPDATE_MANIFEST_VERSION);
    put_u16(out + 6, STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE);
    put_u32(out + 8, (uint32_t)total);
    put_u16(out + 12, (uint16_t)m->entry_count);
    put_u16(out + 14, STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE);
    put_u32(out + 20, m->security_version);
    memcpy(out + 24, m->key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    put_u64(out + 32, m->release_id);
    put_u64(out + 40, m->minimum_from_release);
    put_u64(out + 48, m->issued_at);
    put_u64(out + 56, m->expires_at);
    put_u16(out + 64, m->slot_layout_version);
    put_u16(out + 66, m->bundle_kind);
    for (i = 0; i < m->entry_count; ++i) {
        const struct starstruck_update_manifest_entry *e = &m->entries[i];
        uint8_t *p = out + STARSTRUCK_UPDATE_MANIFEST_HEADER_SIZE +
                     (size_t)i * STARSTRUCK_UPDATE_MANIFEST_ENTRY_SIZE;
        size_t len = 0;

        while (len < STARSTRUCK_UPDATE_MANIFEST_NAME_SIZE && e->name[len] != '\0')
            ++len;

        put_u32(p, e->role);
        put_u64(p + 8, e->file_size);
        memcpy(p + 16, e->sha512, STARSTRUCK_BOOT_MANIFEST_SHA512_SIZE);
        memcpy(p + 80, e->name, len);
    }
    memcpy(out + total - STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE, m->signature,
           STARSTRUCK_UPDATE_MANIFEST_SIGNATURE_SIZE);
    return total;
}
