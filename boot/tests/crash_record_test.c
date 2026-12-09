#include "crash_record.h"
#include "boot_state.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static void seal(struct starstruck_crash_record *record)
{
    record->checksum = starstruck_boot_state_crc32(
        record, offsetof(struct starstruck_crash_record, checksum));
}

static struct starstruck_crash_record make_record(void)
{
    struct starstruck_crash_record record;

    (void)memset(&record, 0, sizeof(record));
    record.magic = STARSTRUCK_CRASH_RECORD_MAGIC;
    record.version = STARSTRUCK_CRASH_RECORD_VERSION;
    record.structure_size = STARSTRUCK_CRASH_RECORD_SIZE;
    record.boot_id = 123u;
    record.reason = STARSTRUCK_CRASH_REASON_KERNEL_PANIC;
    record.cpu_id = 0u;
    record.instruction_pointer = 0x1000u;
    record.stack_pointer = 0x8000u;
    record.frame_pointer = 0x8100u;
    record.message_size = 7u;
    (void)memcpy(record.message, "panic!", 7u);
    seal(&record);
    return record;
}

int main(void)
{
    struct starstruck_crash_record record = make_record();
    struct starstruck_crash_record damaged;

    CHECK(sizeof(record) == STARSTRUCK_CRASH_RECORD_SIZE);
    CHECK(starstruck_crash_record_validate(&record, sizeof(record)) == 1);
    CHECK(starstruck_crash_record_validate(&record, sizeof(record) - 1u) == 0);
    CHECK(starstruck_crash_record_validate(NULL, 0u) == 0);

    damaged = record;
    damaged.instruction_pointer++;
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.version++;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.reason = 99u;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.message_size = STARSTRUCK_CRASH_MESSAGE_CAPACITY + 1u;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.flags = (uint64_t)1u << 20;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.reserved = 1u;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.reserved_tail = 1u;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    damaged = record;
    damaged.magic = 0u;
    seal(&damaged);
    CHECK(starstruck_crash_record_validate(&damaged, sizeof(damaged)) == 0);

    if (failures != 0u) {
        (void)fprintf(stderr, "%u crash-record test(s) failed\n", failures);
        return 1;
    }

    (void)puts("Crash-record tests passed");
    return 0;
}
