#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "pmm_boot.h"

static struct starstruck_memory_map_entry test_map[3]
    __attribute__((aligned(4096)));
static struct starstruck_pmm_frame_metadata test_metadata[512]
    __attribute__((aligned(4096)));

int main(void)
{
    struct starstruck_boot_info info;
    struct starstruck_pmm pmm;
    uint64_t page;

    memset(&info, 0, sizeof(info));
    test_map[0].physical_base = 0x00100000U;
    test_map[0].page_count = 32U;
    test_map[0].type = STARSTRUCK_MEMORY_USABLE;
    test_map[0].attributes = 0U;

    info.version = STARSTRUCK_BOOT_INFO_VERSION;
    info.structure_size = sizeof(info);
    info.kernel_physical_base = 0x00100000U;
    info.kernel_size = 0x2000U;
    info.memory_map_physical_address = 0x00104000U;
    info.memory_map_entry_size = sizeof(test_map[0]);
    info.memory_map_entry_count = 1U;
    info.frame_metadata_physical_base = 0x00106000U;
    info.frame_metadata_size = 0x1000U;
    info.frame_metadata_capacity = 32U;

    memset(test_metadata, 0xA5, sizeof(test_metadata));
    assert(starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    assert(test_metadata[0].mapping_references == 0U);
    assert(test_metadata[0].transient_pins == 0U);
    /* Kernel, map, and frame metadata allocations are reserved. */
    assert(pmm.managed_pages == 28U);
    assert(pmm.free_pages == 28U);
    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(page == 0x00102000U);
    assert(page != info.kernel_physical_base);
    assert(page != info.memory_map_physical_address);
    assert(page != info.frame_metadata_physical_base);

    info.initrd_physical_base = 0x00103000U;
    info.initrd_size = 0x1000U;
    assert(starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    assert(pmm.managed_pages == 27U);

    info.initrd_size = 0U;
    assert(!starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));

    info.initrd_physical_base = 0U;
    info.frame_metadata_capacity = 1U;
    assert(!starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    info.frame_metadata_capacity = 32U;
    info.recovery_info_physical_address = 0x00105000U;
    info.recovery_info_size = 4096U;
    info.flags = STARSTRUCK_BOOT_FLAG_RECOVERY;
    /* Recovery memory is rejected until its full mapping contract exists. */
    assert(!starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    info.recovery_info_physical_address = 0U;
    info.recovery_info_size = 0U;
    info.flags = 0U;

    /* Reclaimed boot-services memory joins the pool after handoff. */
    test_map[1].physical_base = 0x00200000U;
    test_map[1].page_count = 16U;
    test_map[1].type = STARSTRUCK_MEMORY_RESERVED;
    test_map[2].physical_base = 0x00300000U;
    test_map[2].page_count = 8U;
    test_map[2].type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    info.memory_map_entry_count = 3U;
    info.frame_metadata_capacity = 40U;
    assert(starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    assert(pmm.managed_pages == 28U + 8U);
    assert(starstruck_pmm_validate(&pmm));

    /* Metadata sized for USABLE frames only is no longer enough. */
    info.frame_metadata_capacity = 32U;
    assert(!starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    info.frame_metadata_capacity = 40U;

    /* Firmware table pointers keep their page out of the pool. */
    info.acpi_rsdp_physical_address = 0x00302014U;
    info.smbios_entry_physical_address = 0x00305000U;
    assert(starstruck_pmm_bootstrap_with_metadata(&pmm, &info, test_map, test_metadata));
    assert(pmm.managed_pages == 28U + 6U);
    {
        size_t i;
        for (i = 0U; i < 34U; ++i) {
            assert(starstruck_pmm_alloc_page(&pmm, &page));
            assert(page != 0x00302000U && page != 0x00305000U);
        }
        assert(!starstruck_pmm_alloc_page(&pmm, &page));
    }
    return 0;
}
