#include "boot_info_builder.h"

#include <assert.h>
#include <stdio.h>

static void test_valid_record(void)
{
    struct starstruck_boot_info info;
    unsigned char *bytes = (unsigned char *)&info;
    size_t i;

    for (i = 0U; i < sizeof(info); ++i) bytes[i] = 0xA5U;
    assert(starstruck_boot_info_build_uefi(
        &info, 0x200000ULL, 0x5000ULL, 0x201000ULL, 0x800000ULL, 12U, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_OK);
    assert(info.version == STARSTRUCK_BOOT_INFO_VERSION);
    assert(info.structure_size == sizeof(info));
    assert(info.flags == STARSTRUCK_BOOT_FLAG_UEFI);
    assert(info.boot_mode == STARSTRUCK_BOOT_MODE_UEFI);
    assert(info.kernel_physical_base == 0x200000ULL);
    assert(info.kernel_size == 0x5000ULL);
    assert(info.kernel_entry == 0x201000ULL);
    assert(info.memory_map_physical_address == 0x800000ULL);
    assert(info.memory_map_entry_size == sizeof(struct starstruck_memory_map_entry));
    assert(info.memory_map_entry_count == 12U);
    assert(info.frame_metadata_physical_base == 0x900000ULL);
    assert(info.frame_metadata_size == 0x1000ULL);
    assert(info.frame_metadata_capacity == 512U);
    assert(info.kernel_stack_physical_base == 0xA00000ULL);
    assert(info.kernel_stack_size == 0x10000ULL);
    assert(info.framebuffer.physical_base == 0U);
    assert(info.acpi_rsdp_physical_address == 0U);
    assert(info.initrd_size == 0U);
}

static void test_rejects_bad_arguments(void)
{
    struct starstruck_boot_info info;
    assert(starstruck_boot_info_build_uefi(NULL, 0x200000, 0x1000, 0x200000, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000, 0x200000, 0x800000, 0, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000, 0x200000, 0x800000, 257, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_LIMIT);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000, 0x200000, 0, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0, 0x200000, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U,
        0xA00000ULL, 0x3000ULL) == STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U,
        0x200000ULL, 0x10000ULL) == STARSTRUCK_BOOT_INFO_BUILD_RANGE);
}

static void test_rejects_invalid_metadata(void)
{
    struct starstruck_boot_info info;
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0U, 0x1000U, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0x900001U, 0x1000U, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0x900000U, 0x1000U, 1025U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    /* A full page holds exactly 4096 / 4 = 1024 records. */
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, 0x900000U, 0x1000U, 1024U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_OK);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000,
        0x200000, 0x800000, 1, UINT64_MAX - 0xFFFU, 0x2000U, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
}

static void test_rejects_invalid_ranges(void)
{
    struct starstruck_boot_info info;
    assert(starstruck_boot_info_build_uefi(&info, 0x200001, 0x1000, 0x200100, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000, 0x200000, 0x800001, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, 0x200000, 0x1000, 0x201000, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) ==
        STARSTRUCK_BOOT_INFO_BUILD_RANGE);
    assert(starstruck_boot_info_build_uefi(&info, UINT64_MAX - 0xFFF, 0x2000,
        UINT64_MAX - 0xFFF, 0x800000, 1, 0x900000ULL, 0x1000ULL, 512U, 0xA00000ULL, 0x10000ULL) == STARSTRUCK_BOOT_INFO_BUILD_RANGE);
}

int main(void)
{
    test_valid_record();
    test_rejects_bad_arguments();
    test_rejects_invalid_ranges();
    test_rejects_invalid_metadata();
    puts("UEFI boot-info builder tests passed.");
    return 0;
}
