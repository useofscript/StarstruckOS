#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "pmm_boot.h"

static struct starstruck_memory_map_entry test_map[1]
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
    return 0;
}
