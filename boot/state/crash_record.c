#include "crash_record.h"

#include "boot_state.h"

#include <stddef.h>

_Static_assert(sizeof(struct starstruck_crash_record) ==
               STARSTRUCK_CRASH_RECORD_SIZE,
               "crash record size changed");
_Static_assert(offsetof(struct starstruck_crash_record, checksum) == 200,
               "crash record checksum offset changed");

int starstruck_crash_record_validate(
    const struct starstruck_crash_record *record,
    size_t available_size)
{
    uint32_t expected_crc;

    if (record == NULL || available_size < STARSTRUCK_CRASH_RECORD_SIZE)
        return 0;

    if (record->magic != STARSTRUCK_CRASH_RECORD_MAGIC ||
        record->version != STARSTRUCK_CRASH_RECORD_VERSION ||
        record->structure_size != STARSTRUCK_CRASH_RECORD_SIZE ||
        record->reserved != 0u ||
        record->reserved_tail != 0u)
        return 0;

    if (record->reason < STARSTRUCK_CRASH_REASON_KERNEL_PANIC ||
        record->reason > STARSTRUCK_CRASH_REASON_ASSERTION)
        return 0;

    if (record->message_size > STARSTRUCK_CRASH_MESSAGE_CAPACITY ||
        (record->flags & ~((uint64_t)STARSTRUCK_CRASH_KNOWN_FLAGS)) != 0u)
        return 0;

    expected_crc = starstruck_boot_state_crc32(
        record, offsetof(struct starstruck_crash_record, checksum));

    return expected_crc == record->checksum;
}
