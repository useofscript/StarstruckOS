#include "recovery_validate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int failures;
#define CHECK(x) do { if (!(x)) { \
    (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
    ++failures; \
} } while (0)

int main(void)
{
    struct starstruck_memory_map_entry map[2];
    struct starstruck_recovery_info info;

    (void)memset(map, 0, sizeof(map));
    map[0].physical_base = 0x100000u;
    map[0].page_count = 16u;
    map[0].type = STARSTRUCK_MEMORY_RESERVED;
    map[1].physical_base = 0x200000u;
    map[1].page_count = 32u;
    map[1].type = STARSTRUCK_MEMORY_USABLE;

    CHECK(starstruck_memory_range_in_type(
        0x101000u, 0x2000u, map, 2u, sizeof(map[0]),
        STARSTRUCK_MEMORY_RESERVED) == 1);
    CHECK(starstruck_memory_range_in_type(
        0x10F000u, 0x2000u, map, 2u, sizeof(map[0]),
        STARSTRUCK_MEMORY_RESERVED) == 0);
    CHECK(starstruck_memory_range_in_type(
        UINT64_MAX - 3u, 8u, map, 2u, sizeof(map[0]),
        STARSTRUCK_MEMORY_RESERVED) == 0);
    CHECK(starstruck_memory_range_in_type(
        0x200000u, 0x1000u, map, 2u, sizeof(map[0]),
        STARSTRUCK_MEMORY_RESERVED) == 0);
    CHECK(starstruck_memory_range_in_type(
        0x100000u, 0u, map, 2u, sizeof(map[0]),
        STARSTRUCK_MEMORY_RESERVED) == 0);
    CHECK(starstruck_memory_range_in_type(
        0x100000u, 0x1000u, map, 2u, 0u,
        STARSTRUCK_MEMORY_RESERVED) == 0);

    (void)memset(&info, 0, sizeof(info));
    info.version = STARSTRUCK_RECOVERY_INFO_VERSION;
    info.structure_size = sizeof(info);
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 1);

    info.crash_record_physical_address = 0x101000u;
    info.crash_record_size = 208u;
    info.flags = STARSTRUCK_RECOVERY_FLAG_CRASH_DATA_VALID;
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 1);

    info.crash_record_physical_address = 0x200000u;
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 0);

    info.crash_record_physical_address = 0x101000u;
    info.flags = 0u;
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 0);

    info.crash_record_physical_address = 0u;
    info.crash_record_size = 0u;
    info.flags = 0u;
    info.reserved0 = 1u;
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 0);

    info.reserved0 = 0u;
    info.version++;
    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info), map, 2u, sizeof(map[0])) == 0);

    CHECK(starstruck_recovery_info_validate(
        &info, sizeof(info) - 1u, map, 2u, sizeof(map[0])) == 0);

    if (failures != 0u) {
        (void)fprintf(stderr, "%u recovery validation test(s) failed\n", failures);
        return 1;
    }
    (void)puts("Recovery handoff validation tests passed");
    return 0;
}
