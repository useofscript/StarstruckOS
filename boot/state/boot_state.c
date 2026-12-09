#include "boot_state.h"

#include <stddef.h>

#define STARSTRUCK_CRC32_POLYNOMIAL 0xEDB88320u
#define STARSTRUCK_SEQUENCE_HALF_RANGE (UINT64_C(1) << 63)

_Static_assert(sizeof(struct starstruck_boot_state_record) ==
               STARSTRUCK_BOOT_STATE_RECORD_SIZE,
               "boot-state record size changed");
_Static_assert(offsetof(struct starstruck_boot_state_record, checksum) == 44,
               "boot-state checksum offset changed");

uint32_t starstruck_boot_state_crc32(const void *data, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned int bit;

    if (data == NULL && size != 0u)
        return 0u;

    for (i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (bit = 0; bit < 8u; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (STARSTRUCK_CRC32_POLYNOMIAL & mask);
        }
    }

    return ~crc;
}

int starstruck_boot_state_validate(
    const struct starstruck_boot_state_record *record,
    size_t available_size)
{
    uint32_t expected_crc;

    if (record == NULL || available_size < STARSTRUCK_BOOT_STATE_RECORD_SIZE)
        return 0;

    if (record->magic != STARSTRUCK_BOOT_STATE_MAGIC ||
        record->version != STARSTRUCK_BOOT_STATE_VERSION ||
        record->structure_size != STARSTRUCK_BOOT_STATE_RECORD_SIZE ||
        record->reserved != 0u)
        return 0;

    if (record->status < STARSTRUCK_BOOT_STATE_ATTEMPT_PENDING ||
        record->status > STARSTRUCK_BOOT_STATE_REPAIR_ROLLED_BACK)
        return 0;

    if (record->failure_reason >
        STARSTRUCK_BOOT_STATE_REASON_UPDATE_FAILURE)
        return 0;

    expected_crc = starstruck_boot_state_crc32(
        record, offsetof(struct starstruck_boot_state_record, checksum));

    return expected_crc == record->checksum;
}

static int sequence_is_newer(uint64_t candidate, uint64_t reference)
{
    const uint64_t delta = candidate - reference;

    return delta != 0u && delta < STARSTRUCK_SEQUENCE_HALF_RANGE;
}

int starstruck_boot_state_select(
    const struct starstruck_boot_state_record *slot_a,
    size_t slot_a_size,
    const struct starstruck_boot_state_record *slot_b,
    size_t slot_b_size)
{
    const int valid_a = starstruck_boot_state_validate(slot_a, slot_a_size);
    const int valid_b = starstruck_boot_state_validate(slot_b, slot_b_size);

    if (!valid_a && !valid_b)
        return -1;
    if (valid_a && !valid_b)
        return 0;
    if (!valid_a && valid_b)
        return 1;

    return sequence_is_newer(slot_b->sequence, slot_a->sequence) ? 1 : 0;
}
