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

static void seal(struct starstruck_boot_state_record *record)
{
    record->checksum = starstruck_boot_state_crc32(
        record, offsetof(struct starstruck_boot_state_record, checksum));
}

static struct starstruck_boot_state_record make_record(uint64_t sequence)
{
    struct starstruck_boot_state_record record;

    (void)memset(&record, 0, sizeof(record));
    record.magic = STARSTRUCK_BOOT_STATE_MAGIC;
    record.version = STARSTRUCK_BOOT_STATE_VERSION;
    record.structure_size = STARSTRUCK_BOOT_STATE_RECORD_SIZE;
    record.sequence = sequence;
    record.boot_id = sequence + 100u;
    record.status = STARSTRUCK_BOOT_STATE_ATTEMPT_PENDING;
    record.boot_attempt_count = 1u;
    record.failure_reason = STARSTRUCK_BOOT_STATE_REASON_NONE;
    seal(&record);
    return record;
}

int main(void)
{
    struct starstruck_boot_state_record a = make_record(10u);
    struct starstruck_boot_state_record b = make_record(11u);
    struct starstruck_boot_state_record damaged;\n    static const char crc_vector[] = "123456789";

    CHECK(sizeof(a) == STARSTRUCK_BOOT_STATE_RECORD_SIZE);\n    CHECK(starstruck_boot_state_crc32(crc_vector, 9u) == 0xCBF43926u);
    CHECK(starstruck_boot_state_validate(&a, sizeof(a)) == 1);
    CHECK(starstruck_boot_state_validate(&a, sizeof(a) - 1u) == 0);
    CHECK(starstruck_boot_state_select(&a, sizeof(a), &b, sizeof(b)) == 1);
    CHECK(starstruck_boot_state_select(&b, sizeof(b), &a, sizeof(a)) == 0);

    damaged = a;
    damaged.boot_attempt_count++;
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    damaged = a;
    damaged.reserved = 1u;
    seal(&damaged);
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    damaged = a;
    damaged.version++;
    seal(&damaged);
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    damaged = a;
    damaged.status = 99u;
    seal(&damaged);
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    damaged = a;
    damaged.failure_reason = 99u;
    seal(&damaged);
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    damaged = a;
    damaged.magic = 0u;
    seal(&damaged);
    CHECK(starstruck_boot_state_validate(&damaged, sizeof(damaged)) == 0);

    CHECK(starstruck_boot_state_select(NULL, 0u, &b, sizeof(b)) == 1);
    CHECK(starstruck_boot_state_select(NULL, 0u, NULL, 0u) == -1);

    a = make_record(UINT64_MAX);
    b = make_record(0u);
    CHECK(starstruck_boot_state_select(&a, sizeof(a), &b, sizeof(b)) == 1);

    a = make_record(42u);
    b = make_record(42u);
    CHECK(starstruck_boot_state_select(&a, sizeof(a), &b, sizeof(b)) == 0);

    if (failures != 0u) {
        (void)fprintf(stderr, "%u boot-state test(s) failed\n", failures);
        return 1;
    }

    (void)puts("Boot-state record tests passed");
    return 0;
}
