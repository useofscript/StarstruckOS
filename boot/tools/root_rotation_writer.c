#include "root_rotation_writer.h"

#include <string.h>

#include "monocypher-ed25519.h"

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

void starstruck_root_rotation_write(
    uint64_t number, uint64_t issued_at,
    const uint8_t old_secret[64], const uint8_t new_secret[64],
    uint8_t out[STARSTRUCK_ROOT_ROTATION_SIZE])
{
    uint8_t old_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];

    memset(out, 0, STARSTRUCK_ROOT_ROTATION_SIZE);
    starstruck_boot_key_id(old_secret + 32, old_id);
    put_u32(out, STARSTRUCK_ROOT_ROTATION_MAGIC);
    put_u16(out + 4, STARSTRUCK_ROOT_ROTATION_VERSION);
    put_u16(out + 6, STARSTRUCK_ROOT_ROTATION_SIZE);
    put_u64(out + 8, number);
    put_u64(out + 16, issued_at);
    memcpy(out + 24, old_id, sizeof(old_id));
    memcpy(out + 32, new_secret + 32, STARSTRUCK_BOOT_PUBLIC_KEY_SIZE);
    crypto_ed25519_sign(out + STARSTRUCK_ROOT_ROTATION_BODY_SIZE, old_secret,
                        out, STARSTRUCK_ROOT_ROTATION_BODY_SIZE);
    crypto_ed25519_sign(out + STARSTRUCK_ROOT_ROTATION_BODY_SIZE +
                            STARSTRUCK_ROOT_ROTATION_SIGNATURE_SIZE,
                        new_secret, out, STARSTRUCK_ROOT_ROTATION_BODY_SIZE);
}
