#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "boot_metadata.h"
#include "boot_page_tables.h"

static void setup_info(
    struct starstruck_boot_info *info,
    struct starstruck_memory_map_entry *map)
{
    memset(info, 0, sizeof(*info));
    map[0] = (struct starstruck_memory_map_entry){
        0U, 1U, STARSTRUCK_MEMORY_RESERVED, 0U};
    map[1] = (struct starstruck_memory_map_entry){
        0x00100000ULL, 2U, STARSTRUCK_MEMORY_USABLE, 0U};
    map[2] = (struct starstruck_memory_map_entry){
        0x00102000ULL, 2U, STARSTRUCK_MEMORY_RESERVED, 0U};
    map[3] = (struct starstruck_memory_map_entry){
        0x00104000ULL, 1U, STARSTRUCK_MEMORY_USABLE, 0U};
    map[4] = (struct starstruck_memory_map_entry){
        0x00105000ULL, 1U, STARSTRUCK_MEMORY_RESERVED, 0U};
    map[5] = (struct starstruck_memory_map_entry){
        0x00106000ULL, 4U, STARSTRUCK_MEMORY_RESERVED, 0U};
    map[6] = (struct starstruck_memory_map_entry){
        0x0010A000ULL, 1U, STARSTRUCK_MEMORY_USABLE, 0U};
    info->version = STARSTRUCK_BOOT_INFO_VERSION;
    info->structure_size = sizeof(*info);
    info->kernel_physical_base = 0x00200000ULL;
    info->kernel_size = 0x1000ULL;
    info->kernel_entry = 0x00200000ULL;
    info->memory_map_physical_address = 0x00300000ULL;
    info->memory_map_entry_size = sizeof(*map);
    info->memory_map_entry_count = 7U;
    info->frame_metadata_physical_base = 0x00102000ULL;
    info->frame_metadata_size = 0x2000ULL;
    info->frame_metadata_capacity = 768U;
    info->kernel_stack_physical_base = 0x00106000ULL;
    info->kernel_stack_size = 0x4000ULL;
}

static void test_boot_metadata_range(void)
{
    struct starstruck_boot_info info;
    struct starstruck_memory_map_entry map[7];

    setup_info(&info, map);
    assert(starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));

    info.frame_metadata_capacity = 3U;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    info.frame_metadata_physical_base += 1U;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    info.frame_metadata_size = 0x1000ULL;
    info.frame_metadata_capacity =
        0x1000U / STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE + 1U;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    info.frame_metadata_physical_base = info.kernel_physical_base;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    info.frame_metadata_physical_base = info.memory_map_physical_address;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    info.frame_metadata_physical_base = 0x00100000ULL;
    info.frame_metadata_size = 0x3000ULL;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    map[2].type = STARSTRUCK_MEMORY_USABLE;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    assert(!starstruck_boot_metadata_validate(&info, map, 3U, 0x00400000ULL));
    setup_info(&info, map);
    info.kernel_stack_physical_base += 1U;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    map[5].type = STARSTRUCK_MEMORY_USABLE;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    map[4].type = STARSTRUCK_MEMORY_USABLE;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));

    /* Reclaimable boot memory is handed to the allocator, so the frame
     * metadata and kernel stack must never sit inside it. */
    setup_info(&info, map);
    map[2].type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    setup_info(&info, map);
    map[5].type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));

    /* Reclaimable frames need metadata records just like usable ones. */
    setup_info(&info, map);
    map[0].type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    info.frame_metadata_capacity = 4U;
    assert(!starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
    info.frame_metadata_capacity = 5U;
    assert(starstruck_boot_metadata_validate(&info, map, 7U, 0x00400000ULL));
}

static void set_table_entry(uint64_t *table, uint64_t index, uint64_t value)
{
    table[index] = value;
}

static void test_identity_rw_nx_page_tables(void)
{
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint64_t *pdpt = aligned_alloc(4096U, 4096U);
    uint64_t *pd = aligned_alloc(4096U, 4096U);
    uint64_t *pt = aligned_alloc(4096U, 4096U);
    uint8_t *metadata = aligned_alloc(2U * 1024U * 1024U, 2U * 1024U * 1024U);
    uint64_t address, i4, i3, i2, i1;

    assert(root != NULL && pdpt != NULL && pd != NULL && pt != NULL &&
        metadata != NULL);
    memset(root, 0, 4096U);
    memset(pdpt, 0, 4096U);
    memset(pd, 0, 4096U);
    memset(pt, 0, 4096U);
    address = (uint64_t)(uintptr_t)metadata;
    i4 = (address >> 39) & 0x1FFU;
    i3 = (address >> 30) & 0x1FFU;
    i2 = (address >> 21) & 0x1FFU;
    i1 = (address >> 12) & 0x1FFU;
    set_table_entry(root, i4, (uint64_t)(uintptr_t)pdpt | 0x003U);
    set_table_entry(pdpt, i3, (uint64_t)(uintptr_t)pd | 0x003U);
    set_table_entry(pd, i2, (uint64_t)(uintptr_t)pt | 0x003U);
    set_table_entry(pt, i1, address | 0x003U | (1ULL << 63));
    set_table_entry(pt, i1 + 1U,
        (address + 4096U) | 0x003U | (1ULL << 63));

    assert(starstruck_x64_identity_range_rw_nx(root, address, 8192U));
    pt[i1 + 1U] = 0U;
    assert(!starstruck_x64_identity_range_rw_nx(root, address, 8192U));
    pt[i1 + 1U] = (address + 4096U) | 0x003U;
    assert(!starstruck_x64_identity_range_rw_nx(root, address, 8192U));
    pt[i1 + 1U] = (address + 4096U) | 0x007U | (1ULL << 63);
    assert(!starstruck_x64_identity_range_rw_nx(root, address, 8192U));
    pt[i1 + 1U] = (address + 4096U) | 0x003U | (1ULL << 63);
    pd[i2] &= ~0x002ULL;
    assert(!starstruck_x64_identity_range_rw_nx(root, address, 8192U));
    pd[i2] |= 0x002ULL;
    assert(!starstruck_x64_identity_range_rw_nx(root, address, 0U));

    free(metadata);
    free(pt);
    free(pd);
    free(pdpt);
    free(root);
}

int main(void)
{
    test_boot_metadata_range();
    test_identity_rw_nx_page_tables();
    return 0;
}
