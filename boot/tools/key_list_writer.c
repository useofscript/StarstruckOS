#include "key_list_writer.h"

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

size_t starstruck_key_list_write(const struct starstruck_key_list *l,
                                 uint8_t *out, size_t capacity)
{
    size_t total;
    uint32_t i;

    if (l == NULL || out == NULL || l->key_count == 0u ||
        l->key_count > STARSTRUCK_KEY_LIST_MAX_KEYS)
        return 0;
    total = STARSTRUCK_KEY_LIST_HEADER_SIZE +
            (size_t)l->key_count * STARSTRUCK_KEY_LIST_ENTRY_SIZE +
            STARSTRUCK_KEY_LIST_SIGNATURE_SIZE;
    if (capacity < total)
        return 0;
    memset(out, 0, total);
    put_u32(out, STARSTRUCK_KEY_LIST_MAGIC);
    put_u16(out + 4, STARSTRUCK_KEY_LIST_VERSION);
    put_u16(out + 6, STARSTRUCK_KEY_LIST_HEADER_SIZE);
    put_u32(out + 8, (uint32_t)total);
    put_u16(out + 12, (uint16_t)l->key_count);
    put_u16(out + 14, STARSTRUCK_KEY_LIST_ENTRY_SIZE);
    put_u64(out + 16, l->sequence);
    put_u64(out + 24, l->issued_at);
    put_u64(out + 32, l->expires_at);
    memcpy(out + 40, l->root_key_id, STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE);
    for (i = 0; i < l->key_count; ++i) {
        const struct starstruck_key_list_entry *e = &l->keys[i];
        uint8_t *p = out + STARSTRUCK_KEY_LIST_HEADER_SIZE +
                     (size_t)i * STARSTRUCK_KEY_LIST_ENTRY_SIZE;

        memcpy(p, e->public_key, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
        put_u64(p + 32, e->not_before);
        put_u64(p + 40, e->not_after);
        put_u32(p + 48, e->usage);
    }
    memcpy(out + total - STARSTRUCK_KEY_LIST_SIGNATURE_SIZE, l->signature,
           STARSTRUCK_KEY_LIST_SIGNATURE_SIZE);
    return total;
}
