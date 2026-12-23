#include <efi.h>
#include <cpuid.h>
#include <efilib.h>
#include "config.h"
#include "elf64.h"
#include "memory_map.h"
#include "boot_info_builder.h"
#include "x64_stack.h"
#include "pe_sections.h"
#include "x64_handoff_map.h"
#include "x64_paging.h"
#include "x64_transition.h"
#include "framebuffer.h"
#include "gop.h"
#include "boot_menu.h"
#include "frame_metadata.h"
#include "boot_signature.h"
#include "trusted_keys.h"

#define STARSTRUCK_CONFIG_PATH L"\\EFI\\STARSTRUCK\\starstruck.conf"
#define STARSTRUCK_MANIFEST_PATH L"\\EFI\\STARSTRUCK\\boot.manifest"

static VOID debug_write_u32(UINT32 value)
{
    char digits[10];
    UINTN count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count > 0U) {
        char character = digits[--count];
        __asm__ __volatile__("outb %0, $0xE9" : : "a"(character));
    }
}

static VOID debug_write(const char *text)
{
    while (*text != '\0') {
        __asm__ __volatile__("outb %0, %1" : : "a"(*text), "Nd"(0xE9));
        ++text;
    }
}

static VOID console_write(EFI_SYSTEM_TABLE *system_table, CHAR16 *text)
{
    if (system_table != NULL && system_table->ConOut != NULL) {
        (void)uefi_call_wrapper(
            system_table->ConOut->OutputString,
            2,
            system_table->ConOut,
            text);
    }
}

static VOID console_write_number(EFI_SYSTEM_TABLE *system_table, UINTN value)
{
    CHAR16 digits[11];
    UINTN count = 0;

    do {
        digits[count++] = (CHAR16)(L'0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < 10U);

    while (count > 0U) {
        CHAR16 character[2];
        character[0] = digits[--count];
        character[1] = L'\0';
        console_write(system_table, character);
    }
}


static int uefi_allocate_kernel_pages(
    uint64_t physical_address,
    uint64_t page_count,
    void **mapping,
    void *context)
{
    EFI_BOOT_SERVICES *boot_services = (EFI_BOOT_SERVICES *)context;
    EFI_PHYSICAL_ADDRESS address = (EFI_PHYSICAL_ADDRESS)physical_address;
    EFI_STATUS status;

    if (boot_services == NULL || mapping == NULL ||
        page_count == 0U || page_count > (uint64_t)(~(UINTN)0)) {
        return -1;
    }
    status = uefi_call_wrapper(
        boot_services->AllocatePages,
        4,
        AllocateAddress,
        EfiLoaderData,
        (UINTN)page_count,
        &address);
    if (EFI_ERROR(status) || address != (EFI_PHYSICAL_ADDRESS)physical_address) {
        if (!EFI_ERROR(status)) {
            (void)uefi_call_wrapper(
                boot_services->FreePages, 2, address, (UINTN)page_count);
        }
        return -1;
    }
    *mapping = (void *)(UINTN)address;
    return 0;
}

static VOID uefi_release_kernel_pages(
    uint64_t physical_address,
    uint64_t page_count,
    void *context)
{
    EFI_BOOT_SERVICES *boot_services = (EFI_BOOT_SERVICES *)context;
    if (boot_services != NULL && page_count > 0U) {
        (void)uefi_call_wrapper(
            boot_services->FreePages,
            2,
            (EFI_PHYSICAL_ADDRESS)physical_address,
            (UINTN)page_count);
    }
}

#define STARSTRUCK_BOOT_MAP_PAGES 2U
#define STARSTRUCK_BOOT_INFO_PAGES 1U
#define STARSTRUCK_RAW_MAP_PAGES 16U
#define STARSTRUCK_KERNEL_STACK_PAGES 17U
#define STARSTRUCK_PAGE_TABLE_POOL_PAGES 128U
#define STARSTRUCK_UEFI_PAGE_SIZE 4096ULL

struct starstruck_boot_artifacts {
    EFI_PHYSICAL_ADDRESS raw_map_address;
    EFI_PHYSICAL_ADDRESS memory_map_address;
    EFI_PHYSICAL_ADDRESS boot_info_address;
    EFI_PHYSICAL_ADDRESS stack_allocation_address;
    EFI_PHYSICAL_ADDRESS page_table_pool_address;
    EFI_PHYSICAL_ADDRESS frame_metadata_address;
    UINT64 frame_metadata_size;
    UINT64 frame_metadata_capacity;
    UINTN frame_metadata_pages;
    UINT64 page_table_root;
    UINT64 stack_top;
    UINT64 kernel_base;
    UINT64 kernel_size;
    UINT64 kernel_entry;
    struct starstruck_framebuffer_info framebuffer;
    BOOLEAN has_framebuffer;
    BOOLEAN live_mode;
    UINTN page_table_pool_pages;
    UINTN page_table_pages_used;
    UINTN raw_map_pages;
    UINTN memory_map_pages;
    UINTN boot_info_pages;
    UINTN stack_allocation_pages;
    UINTN normalized_count;
};

static EFI_STATUS allocate_loader_pages(EFI_BOOT_SERVICES *bs, UINTN pages, EFI_PHYSICAL_ADDRESS *address)
{
    if (bs == NULL || address == NULL || pages == 0U) return EFI_INVALID_PARAMETER;
    *address = 0U;
    return uefi_call_wrapper(bs->AllocatePages, 4, AllocateAnyPages, EfiLoaderData, pages, address);
}

static VOID release_boot_artifacts(EFI_BOOT_SERVICES *bs, struct starstruck_boot_artifacts *a)
{
    if (bs == NULL || a == NULL) return;
    if (a->raw_map_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->raw_map_address, a->raw_map_pages);
    if (a->memory_map_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->memory_map_address, a->memory_map_pages);
    if (a->boot_info_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->boot_info_address, a->boot_info_pages);
    if (a->stack_allocation_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->stack_allocation_address, a->stack_allocation_pages);
    if (a->page_table_pool_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->page_table_pool_address, a->page_table_pool_pages);
    if (a->frame_metadata_address != 0U) (void)uefi_call_wrapper(bs->FreePages, 2, a->frame_metadata_address, a->frame_metadata_pages);
    a->raw_map_address = 0U;
    a->memory_map_address = 0U;
    a->boot_info_address = 0U;
    a->stack_allocation_address = 0U;
    a->page_table_pool_address = 0U;
    a->frame_metadata_address = 0U;
    a->frame_metadata_size = 0U;
    a->frame_metadata_capacity = 0U;
    a->frame_metadata_pages = 0U;
    a->page_table_root = 0U;
    a->page_table_pool_pages = 0U;
    a->page_table_pages_used = 0U;
    a->stack_top = 0U;
}

static EFI_STATUS prepare_persistent_boot_info(
    EFI_BOOT_SERVICES *bs,
    const struct starstruck_elf64_plan *plan,
    const struct starstruck_elf64_loaded_image *loaded,
    const struct starstruck_x64_map_range *loader_ranges,
    size_t loader_range_count,
    const struct starstruck_framebuffer_info *framebuffer,
    BOOLEAN has_framebuffer,
    struct starstruck_boot_artifacts *a)
{
    EFI_STATUS status;
    UINTN map_size = STARSTRUCK_RAW_MAP_PAGES * 4096U;
    UINTN map_key = 0U, descriptor_size = 0U;
    UINT32 descriptor_version = 0U, i;
    UINT64 kernel_base = UINT64_MAX, kernel_end = 0U;
    size_t count = 0U;
    struct starstruck_memory_map_entry *map;
    struct starstruck_boot_info *info;
    struct starstruck_x64_stack_layout stack_layout;
    struct starstruck_x64_handoff_inputs handoff_inputs;
    struct starstruck_x64_map_range handoff_ranges[STARSTRUCK_X64_HANDOFF_MAX_RANGES];
    struct starstruck_x64_paging_result paging_result;
    struct starstruck_framebuffer_mapping framebuffer_mapping;
    size_t handoff_count = 0U;

    if (a == NULL) return EFI_INVALID_PARAMETER;
    {
        UINT8 *p = (UINT8 *)a;
        size_t n;
        for (n = 0U; n < sizeof(*a); ++n) p[n] = 0U;
    }
    if (bs == NULL || plan == NULL || loaded == NULL ||
        loader_ranges == NULL || loader_range_count == 0U ||
        loaded->segment_count == 0U || (has_framebuffer && framebuffer == NULL))
        return EFI_INVALID_PARAMETER;

    a->raw_map_pages = STARSTRUCK_RAW_MAP_PAGES;
    status = allocate_loader_pages(bs, a->raw_map_pages, &a->raw_map_address);
    if (EFI_ERROR(status)) goto fail;
    a->memory_map_pages = STARSTRUCK_BOOT_MAP_PAGES;
    status = allocate_loader_pages(bs, a->memory_map_pages, &a->memory_map_address);
    if (EFI_ERROR(status)) goto fail;
    a->boot_info_pages = STARSTRUCK_BOOT_INFO_PAGES;
    status = allocate_loader_pages(bs, a->boot_info_pages, &a->boot_info_address);
    if (EFI_ERROR(status)) goto fail;

    /*
     * Reserve one unmapped guard page followed by a bounded 64 KiB kernel
     * stack. The allocation is retained through metadata construction and is
     * included in the subsequent firmware memory-map snapshot.
     */
    a->stack_allocation_pages = STARSTRUCK_KERNEL_STACK_PAGES;
    status = allocate_loader_pages(bs, a->stack_allocation_pages,
        &a->stack_allocation_address);
    if (EFI_ERROR(status)) goto fail;
    {
        UINT8 *stack_bytes;
        UINT64 byte;
        if (starstruck_x64_stack_layout_build(
                a->stack_allocation_address,
                (uint32_t)a->stack_allocation_pages,
                &stack_layout) != STARSTRUCK_X64_STACK_OK) {
            status = EFI_COMPROMISED_DATA;
            goto fail;
        }
        a->stack_top = stack_layout.stack_top;
        stack_bytes = (UINT8 *)(UINTN)stack_layout.usable_base;
        for (byte = 0U; byte < stack_layout.usable_size; ++byte) {
            stack_bytes[byte] = 0U;
        }
    }
    debug_write("STARSTRUCK UEFI: kernel stack reserved with guard page\r\n");

    a->page_table_pool_pages = STARSTRUCK_PAGE_TABLE_POOL_PAGES;
    status = allocate_loader_pages(bs, a->page_table_pool_pages, &a->page_table_pool_address);
    if (EFI_ERROR(status)) goto fail;
    debug_write("STARSTRUCK UEFI: page-table pool reserved\r\n");

    /*
     * First snapshot sizes the metadata allocation. That allocation is then
     * reserved as EfiLoaderData, and a second snapshot becomes the persistent
     * map used by the kernel. The final snapshot is taken only after all
     * page-backed boot artifacts have been allocated.
     */
    status = uefi_call_wrapper(bs->GetMemoryMap, 5, &map_size,
        (EFI_MEMORY_DESCRIPTOR *)(UINTN)a->raw_map_address,
        &map_key, &descriptor_size, &descriptor_version);
    if (EFI_ERROR(status)) {
        debug_write("STARSTRUCK UEFI: initial memory-map buffer insufficient\r\n");
        goto fail;
    }

    map = (struct starstruck_memory_map_entry *)(UINTN)a->memory_map_address;
    if (starstruck_memory_map_sort((void *)(UINTN)a->raw_map_address,
            (size_t)map_size, (size_t)descriptor_size) != STARSTRUCK_MEMORY_MAP_OK ||
        starstruck_memory_map_normalize((const void *)(UINTN)a->raw_map_address,
            (size_t)map_size, (size_t)descriptor_size, descriptor_version,
            map, STARSTRUCK_MEMORY_MAP_MAX_ENTRIES, &count) != STARSTRUCK_MEMORY_MAP_OK) {
        status = EFI_COMPROMISED_DATA;
        debug_write("STARSTRUCK UEFI: initial memory map failed normalization\r\n");
        goto fail;
    }

    {
        uint64_t metadata_capacity = 0U;
        uint64_t metadata_bytes = 0U;
        uint64_t metadata_pages = 0U;
        UINT8 *metadata;
        UINT64 byte;

        if (starstruck_frame_metadata_size(map, count, &metadata_capacity,
                &metadata_bytes, &metadata_pages) != STARSTRUCK_FRAME_METADATA_OK ||
            metadata_pages == 0U || metadata_pages > (uint64_t)(~(UINTN)0) ||
            metadata_pages > UINT64_MAX / STARSTRUCK_UEFI_PAGE_SIZE) {
            status = EFI_COMPROMISED_DATA;
            goto fail;
        }
        /*
         * One spare page (1,024 frames, 4 MiB of RAM) absorbs firmware frees
         * between this map and the final one before ExitBootServices, which
         * must fit in the same metadata. Capacity fills every allocated page.
         */
        if (metadata_pages >= (uint64_t)(~(UINTN)0) ||
            metadata_pages + 1U > UINT64_MAX / STARSTRUCK_UEFI_PAGE_SIZE) {
            status = EFI_COMPROMISED_DATA;
            goto fail;
        }
        metadata_pages += 1U;
        metadata_capacity = (metadata_pages * STARSTRUCK_UEFI_PAGE_SIZE) /
            STARSTRUCK_FRAME_METADATA_RECORD_SIZE;
        a->frame_metadata_pages = (UINTN)metadata_pages;
        status = allocate_loader_pages(bs, a->frame_metadata_pages,
            &a->frame_metadata_address);
        if (EFI_ERROR(status)) goto fail;
        a->frame_metadata_size = metadata_pages * STARSTRUCK_UEFI_PAGE_SIZE;
        a->frame_metadata_capacity = metadata_capacity;
        metadata = (UINT8 *)(UINTN)a->frame_metadata_address;
        for (byte = 0U; byte < a->frame_metadata_size; ++byte)
            metadata[byte] = 0U;
        (void)metadata_bytes;
    }

    map_size = a->raw_map_pages * STARSTRUCK_UEFI_PAGE_SIZE;
    map_key = 0U;
    descriptor_size = 0U;
    descriptor_version = 0U;
    count = 0U;
    status = uefi_call_wrapper(bs->GetMemoryMap, 5, &map_size,
        (EFI_MEMORY_DESCRIPTOR *)(UINTN)a->raw_map_address,
        &map_key, &descriptor_size, &descriptor_version);
    if (EFI_ERROR(status)) {
        debug_write("STARSTRUCK UEFI: final memory-map buffer insufficient\r\n");
        goto fail;
    }
    if (starstruck_memory_map_sort((void *)(UINTN)a->raw_map_address,
            (size_t)map_size, (size_t)descriptor_size) != STARSTRUCK_MEMORY_MAP_OK ||
        starstruck_memory_map_normalize((const void *)(UINTN)a->raw_map_address,
            (size_t)map_size, (size_t)descriptor_size, descriptor_version,
            map, STARSTRUCK_MEMORY_MAP_MAX_ENTRIES, &count) != STARSTRUCK_MEMORY_MAP_OK) {
        status = EFI_COMPROMISED_DATA;
        debug_write("STARSTRUCK UEFI: final memory map failed normalization\r\n");
        goto fail;
    }
    {
        uint64_t required_capacity = 0U, required_bytes = 0U, required_pages = 0U;
        if (starstruck_frame_metadata_size(map, count, &required_capacity,
                &required_bytes, &required_pages) != STARSTRUCK_FRAME_METADATA_OK ||
            required_capacity > a->frame_metadata_capacity ||
            required_bytes > a->frame_metadata_size ||
            required_pages > a->frame_metadata_pages) {
            status = EFI_COMPROMISED_DATA;
            goto fail;
        }
    }

    for (i = 0U; i < loaded->segment_count; ++i) {
        const struct starstruck_elf64_loaded_segment *s = &loaded->segments[i];
        UINT64 bytes, end;
        if (s->page_count == 0U || s->page_count > UINT64_MAX / STARSTRUCK_UEFI_PAGE_SIZE) {
            status = EFI_COMPROMISED_DATA; goto fail;
        }
        bytes = s->page_count * STARSTRUCK_UEFI_PAGE_SIZE;
        if (s->physical_address > UINT64_MAX - bytes) { status = EFI_COMPROMISED_DATA; goto fail; }
        end = s->physical_address + bytes;
        if (s->physical_address < kernel_base) kernel_base = s->physical_address;
        if (end > kernel_end) kernel_end = end;
    }
    if (kernel_base == UINT64_MAX || kernel_end <= kernel_base) {
        status = EFI_COMPROMISED_DATA; goto fail;
    }

    info = (struct starstruck_boot_info *)(UINTN)a->boot_info_address;
    if (starstruck_boot_info_build_uefi(info, kernel_base, kernel_end - kernel_base,
            loaded->entry_point, a->memory_map_address, (uint32_t)count,
            a->frame_metadata_address, a->frame_metadata_size,
            a->frame_metadata_capacity, stack_layout.usable_base, stack_layout.usable_size) !=
            STARSTRUCK_BOOT_INFO_BUILD_OK) {
        status = EFI_COMPROMISED_DATA; goto fail;
    }
    if (has_framebuffer) {
        if (!starstruck_framebuffer_mapping_range(framebuffer, &framebuffer_mapping)) {
            status = EFI_COMPROMISED_DATA; goto fail;
        }
        info->framebuffer = *framebuffer;
        info->flags |= STARSTRUCK_BOOT_FLAG_FRAMEBUFFER;
        a->framebuffer = *framebuffer;
        a->has_framebuffer = TRUE;
        debug_write("STARSTRUCK UEFI: GOP framebuffer metadata validated\r\n");
    }
    a->normalized_count = (UINTN)count;

    if (starstruck_x64_stack_layout_build(a->stack_allocation_address,
            (uint32_t)a->stack_allocation_pages, &stack_layout) != STARSTRUCK_X64_STACK_OK) {
        status = EFI_COMPROMISED_DATA; goto fail;
    }
    handoff_inputs.kernel_plan = plan;
    handoff_inputs.loaded_kernel = loaded;
    handoff_inputs.boot_info.physical_base = a->boot_info_address;
    handoff_inputs.boot_info.byte_size = a->boot_info_pages * STARSTRUCK_UEFI_PAGE_SIZE;
    handoff_inputs.memory_map.physical_base = a->memory_map_address;
    handoff_inputs.memory_map.byte_size = a->memory_map_pages * STARSTRUCK_UEFI_PAGE_SIZE;
    handoff_inputs.frame_metadata.physical_base = a->frame_metadata_address;
    handoff_inputs.frame_metadata.byte_size = a->frame_metadata_size;
    handoff_inputs.page_table_pool.physical_base = a->page_table_pool_address;
    handoff_inputs.page_table_pool.byte_size = a->page_table_pool_pages * STARSTRUCK_UEFI_PAGE_SIZE;
    handoff_inputs.has_framebuffer = has_framebuffer ? 1 : 0;
    if (has_framebuffer) {
        handoff_inputs.framebuffer.physical_base = framebuffer_mapping.physical_base;
        handoff_inputs.framebuffer.byte_size = framebuffer_mapping.byte_size;
    }
    handoff_inputs.loader_image_ranges = loader_ranges;
    handoff_inputs.loader_image_range_count = loader_range_count;
    handoff_inputs.stack = stack_layout;
    if (starstruck_x64_handoff_map_build(&handoff_inputs, handoff_ranges,
            STARSTRUCK_X64_HANDOFF_MAX_RANGES, &handoff_count) !=
            STARSTRUCK_X64_HANDOFF_MAP_OK) {
        status = EFI_COMPROMISED_DATA; goto fail;
    }
    if (starstruck_x64_paging_build((void *)(UINTN)a->page_table_pool_address,
            a->page_table_pool_address, (uint32_t)a->page_table_pool_pages,
            handoff_ranges, handoff_count, &paging_result) != STARSTRUCK_X64_PAGING_OK) {
        status = EFI_COMPROMISED_DATA; goto fail;
    }
    a->page_table_root = paging_result.root_physical_address;
    a->page_table_pages_used = paging_result.pages_used;
    a->kernel_base = kernel_base;
    a->kernel_size = kernel_end - kernel_base;
    a->kernel_entry = loaded->entry_point;
    debug_write("STARSTRUCK UEFI: handoff mappings validated\r\n");
    debug_write("STARSTRUCK UEFI: page tables constructed and validated\r\n");
    debug_write("STARSTRUCK UEFI: persistent boot information constructed\r\n");
    return EFI_SUCCESS;

fail:
    release_boot_artifacts(bs, a);
    return status;
}

static BOOLEAN cpu_supports_nx(void)
{
    unsigned int eax, ebx, ecx, edx;
    if (__get_cpuid_max(0x80000000U, NULL) < 0x80000001U) return FALSE;
    if (!__get_cpuid(0x80000001U, &eax, &ebx, &ecx, &edx)) return FALSE;
    return (edx & (1U << 20)) != 0U ? TRUE : FALSE;
}

static VOID halt_after_exit_boot_services_failure(void)
    __attribute__((noreturn));

static VOID halt_after_exit_boot_services_failure(void)
{
    debug_write("STARSTRUCK UEFI: ExitBootServices retry failed; halting safely\r\n");
    __asm__ __volatile__("cli");
    for (;;) __asm__ __volatile__("hlt");
}

static EFI_STATUS exit_boot_services_with_retry(
    EFI_HANDLE image_handle,
    EFI_BOOT_SERVICES *bs,
    struct starstruck_boot_artifacts *a)
{
    UINTN attempt;
    struct starstruck_x64_stack_layout stack_layout;

    if (starstruck_x64_stack_layout_build(
            a->stack_allocation_address,
            a->stack_allocation_pages,
            &stack_layout) != STARSTRUCK_X64_STACK_OK)
        return EFI_COMPROMISED_DATA;

    for (attempt = 0U; attempt < 3U; ++attempt) {
        EFI_STATUS status;
        UINTN map_size = a->raw_map_pages * STARSTRUCK_UEFI_PAGE_SIZE;
        UINTN map_key = 0U;
        UINTN descriptor_size = 0U;
        UINT32 descriptor_version = 0U;
        size_t count = 0U;
        struct starstruck_memory_map_entry *map =
            (struct starstruck_memory_map_entry *)(UINTN)a->memory_map_address;
        struct starstruck_boot_info *info =
            (struct starstruck_boot_info *)(UINTN)a->boot_info_address;

        status = uefi_call_wrapper(bs->GetMemoryMap, 5, &map_size,
            (EFI_MEMORY_DESCRIPTOR *)(UINTN)a->raw_map_address,
            &map_key, &descriptor_size, &descriptor_version);
        if (EFI_ERROR(status)) {
            if (attempt != 0U) halt_after_exit_boot_services_failure();
            return status;
        }

        /* Sorting calls no firmware service, so map_key stays valid. */
        if (starstruck_memory_map_sort((void *)(UINTN)a->raw_map_address,
                (size_t)map_size, (size_t)descriptor_size) != STARSTRUCK_MEMORY_MAP_OK ||
            starstruck_memory_map_normalize(
                (const void *)(UINTN)a->raw_map_address,
                (size_t)map_size,
                (size_t)descriptor_size,
                descriptor_version,
                map,
                STARSTRUCK_MEMORY_MAP_MAX_ENTRIES,
                &count) != STARSTRUCK_MEMORY_MAP_OK) {
            if (attempt != 0U) halt_after_exit_boot_services_failure();
            return EFI_COMPROMISED_DATA;
        }

        {
            uint64_t required_capacity = 0U, required_bytes = 0U, required_pages = 0U;
            if (starstruck_frame_metadata_size(map, count, &required_capacity,
                    &required_bytes, &required_pages) != STARSTRUCK_FRAME_METADATA_OK ||
                required_capacity > a->frame_metadata_capacity ||
                required_bytes > a->frame_metadata_size ||
                required_pages > a->frame_metadata_pages) {
                if (attempt != 0U) halt_after_exit_boot_services_failure();
                return EFI_COMPROMISED_DATA;
            }
        }
        if (starstruck_boot_info_build_uefi(
                info,
                a->kernel_base,
                a->kernel_size,
                a->kernel_entry,
                a->memory_map_address,
                (uint32_t)count,
                a->frame_metadata_address,
                a->frame_metadata_size,
                a->frame_metadata_capacity, stack_layout.usable_base, stack_layout.usable_size) != STARSTRUCK_BOOT_INFO_BUILD_OK) {
            if (attempt != 0U) halt_after_exit_boot_services_failure();
            return EFI_COMPROMISED_DATA;
        }
        if (a->has_framebuffer) {
            info->framebuffer = a->framebuffer;
            info->flags |= STARSTRUCK_BOOT_FLAG_FRAMEBUFFER;
        }
        if (a->live_mode)
            info->flags |= STARSTRUCK_BOOT_FLAG_LIVE;
        a->normalized_count = (UINTN)count;

        /* No allocation, free, console, protocol, or other firmware call here. */
        debug_write("STARSTRUCK UEFI: attempting ExitBootServices with fresh map key\r\n");
        status = uefi_call_wrapper(bs->ExitBootServices, 2, image_handle, map_key);
        if (!EFI_ERROR(status)) {
            debug_write("STARSTRUCK UEFI: ExitBootServices succeeded\r\n");
            return EFI_SUCCESS;
        }
        if (status != EFI_INVALID_PARAMETER)
            halt_after_exit_boot_services_failure();
        debug_write("STARSTRUCK UEFI: ExitBootServices map key changed; retrying\r\n");
    }

    halt_after_exit_boot_services_failure();
}

/* Writes ASCII text to the console (reason strings from boot_signature.c). */
static VOID console_write_ascii(EFI_SYSTEM_TABLE *system_table, const char *text)
{
    CHAR16 buffer[96];
    UINTN length = 0U;

    while (*text != '\0') {
        buffer[length++] = (CHAR16)(UINT8)*text++;
        if (length == (sizeof(buffer) / sizeof(buffer[0])) - 1U) {
            buffer[length] = L'\0';
            console_write(system_table, buffer);
            length = 0U;
        }
    }
    buffer[length] = L'\0';
    console_write(system_table, buffer);
}

/* TRUE only when the firmware reports UEFI Secure Boot as enabled. */
static BOOLEAN secure_boot_enabled(EFI_SYSTEM_TABLE *system_table)
{
    UINT8 value = 0U;
    UINTN size = sizeof(value);
    UINT32 attributes = 0U;
    EFI_GUID global = EFI_GLOBAL_VARIABLE;
    EFI_STATUS status;

    if (system_table->RuntimeServices == NULL)
        return FALSE;
    status = uefi_call_wrapper(
        system_table->RuntimeServices->GetVariable, 5,
        L"SecureBoot", &global, &attributes, &size, &value);
    return (!EFI_ERROR(status) && size == sizeof(value) && value == 1U) ? TRUE : FALSE;
}

/*
 * Reads the boot manifest into buffer (capacity MAX_SIZE + 1, so an oversized
 * file is seen as too large). Returns FALSE when there is no manifest file.
 * A read error yields size 0, which the checker reports as damaged.
 */
static BOOLEAN read_boot_manifest(
    EFI_FILE_HANDLE root,
    UINT8 buffer[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 1U],
    UINTN *size)
{
    EFI_FILE_HANDLE file = NULL;
    EFI_STATUS status;
    UINTN total = 0U;

    *size = 0U;
    status = uefi_call_wrapper(
        root->Open, 5, root, &file, STARSTRUCK_MANIFEST_PATH, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status) || file == NULL)
        return FALSE;
    while (total < STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 1U) {
        UINTN chunk = STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 1U - total;
        status = uefi_call_wrapper(file->Read, 3, file, &chunk, buffer + total);
        if (EFI_ERROR(status)) {
            total = 0U;
            break;
        }
        if (chunk == 0U)
            break;
        total += chunk;
    }
    (void)uefi_call_wrapper(file->Close, 1, file);
    *size = total;
    return TRUE;
}

/*
 * Applies the boot signature policy (docs/security/SECURITY_DESIGN.md 4.5)
 * to the kernel bytes already in memory. These are the same bytes that are
 * then validated and loaded, so the file cannot change after the check.
 * Returns TRUE when the kernel may start.
 */
static BOOLEAN check_kernel_signature(
    EFI_FILE_HANDLE root,
    EFI_SYSTEM_TABLE *system_table,
    const char *kernel_path,
    const UINT8 *image,
    UINTN image_size)
{
    UINT8 manifest[STARSTRUCK_BOOT_MANIFEST_MAX_SIZE + 1U];
    UINTN manifest_size = 0U;
    BOOLEAN has_manifest;
    BOOLEAN secure_boot;
    struct starstruck_boot_signature_policy policy;
    struct starstruck_boot_signature_result result;
    const char *reason;

    secure_boot = secure_boot_enabled(system_table);
    debug_write(secure_boot ? "STARSTRUCK UEFI: Secure Boot is on\r\n"
                            : "STARSTRUCK UEFI: Secure Boot is off\r\n");
    has_manifest = read_boot_manifest(root, manifest, &manifest_size);

    policy.keys = starstruck_trusted_boot_keys;
    policy.key_count = starstruck_trusted_boot_key_count;
    policy.minimum_svn = starstruck_boot_minimum_svn;
    policy.enforce = (secure_boot || starstruck_boot_require_signed != 0) ? 1 : 0;
    if (starstruck_boot_require_signed != 0)
        debug_write("STARSTRUCK UEFI: this loader requires signed kernels\r\n");

    starstruck_boot_signature_check(
        &policy, has_manifest ? manifest : NULL, (size_t)manifest_size,
        kernel_path, image, (size_t)image_size, &result);
    reason = starstruck_boot_signature_reason_text(result.reason);
    if (result.reason == STARSTRUCK_BOOT_SIGNATURE_REASON_FORMAT) {
        debug_write("STARSTRUCK UEFI: boot manifest structure error code: ");
        debug_write_u32((UINT32)result.format_error);
        debug_write("\r\n");
    }

    switch (result.decision) {
    case STARSTRUCK_BOOT_SIGNATURE_BOOT_VERIFIED:
        debug_write("STARSTRUCK UEFI: boot signature verified; security version: ");
        debug_write_u32(result.security_version);
        debug_write("\r\n");
        console_write(system_table, L"Kernel signature verified.\r\n");
        return TRUE;
    case STARSTRUCK_BOOT_SIGNATURE_BOOT_UNVERIFIED:
        debug_write("STARSTRUCK UEFI: boot signature UNVERIFIED: ");
        debug_write(reason);
        debug_write("; starting anyway because enforcement is off\r\n");
        console_write(system_table, L"WARNING: UNVERIFIED kernel (");
        console_write_ascii(system_table, reason);
        console_write(system_table, L"). Secure Boot is off, so it starts anyway.\r\n");
        return TRUE;
    case STARSTRUCK_BOOT_SIGNATURE_REFUSE:
    default:
        debug_write("STARSTRUCK UEFI: boot signature check failed: ");
        debug_write(reason);
        debug_write("; kernel refused\r\n");
        console_write(system_table, L"This kernel was not started: ");
        console_write_ascii(system_table, reason);
        console_write(system_table, L".\r\n");
        return FALSE;
    }
}

static EFI_STATUS stage_default_kernel(
    EFI_HANDLE image_handle,
    EFI_FILE_HANDLE *root_handle,
    EFI_SYSTEM_TABLE *system_table,
    const struct starstruck_boot_entry *entry,
    const struct starstruck_x64_map_range *loader_ranges,
    size_t loader_range_count)
{
    EFI_STATUS status;
    EFI_FILE_HANDLE kernel_file = NULL;
    CHAR16 path[STARSTRUCK_CONFIG_PATH_SIZE];
    UINTN path_length = 0U;
    UINTN total_size = 0U;
    UINTN buffer_capacity = 0U;
    UINT64 file_size = 0U;
    UINT8 *image = NULL;
    struct starstruck_elf64_plan plan;
    struct starstruck_elf64_loaded_image loaded;
    int load_result;
    struct starstruck_boot_artifacts artifacts;
    struct starstruck_framebuffer_info framebuffer;
    BOOLEAN has_framebuffer;
    EFI_FILE_HANDLE root;

    if (root_handle == NULL || *root_handle == NULL || system_table == NULL ||
        system_table->BootServices == NULL || entry == NULL || image_handle == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    root = *root_handle;

    while (path_length < STARSTRUCK_CONFIG_PATH_SIZE &&
           entry->kernel_path[path_length] != '\0') {
        path[path_length] = (CHAR16)(UINT8)entry->kernel_path[path_length];
        ++path_length;
    }
    if (path_length == 0U || path_length >= STARSTRUCK_CONFIG_PATH_SIZE) {
        return EFI_INVALID_PARAMETER;
    }
    path[path_length] = L'\0';

    status = uefi_call_wrapper(
        root->Open, 5, root, &kernel_file, path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status) || kernel_file == NULL) {
        debug_write("STARSTRUCK UEFI: configured kernel file could not be opened\r\n");
        return EFI_NOT_FOUND;
    }

    status = uefi_call_wrapper(
        kernel_file->SetPosition,
        2,
        kernel_file,
        (UINT64)~0ULL);
    if (!EFI_ERROR(status)) {
        status = uefi_call_wrapper(kernel_file->GetPosition, 2, kernel_file, &file_size);
    }
    if (EFI_ERROR(status) || file_size == 0U ||
        file_size > STARSTRUCK_ELF64_MAX_IMAGE_SIZE ||
        file_size > (UINT64)(~(UINTN)0)) {
        debug_write("STARSTRUCK UEFI: configured kernel file size is invalid or unavailable\r\n");
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_LOAD_ERROR;
    }
    buffer_capacity = (UINTN)file_size;
    status = uefi_call_wrapper(kernel_file->SetPosition, 2, kernel_file, 0U);
    if (EFI_ERROR(status)) {
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_DEVICE_ERROR;
    }

    status = uefi_call_wrapper(
        system_table->BootServices->AllocatePool,
        3,
        EfiLoaderData,
        buffer_capacity,
        (VOID **)&image);
    if (EFI_ERROR(status) || image == NULL) {
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_OUT_OF_RESOURCES;
    }

    while (total_size < buffer_capacity) {
        UINTN chunk_size = buffer_capacity - total_size;
        status = uefi_call_wrapper(
            kernel_file->Read,
            3,
            kernel_file,
            &chunk_size,
            image + total_size);
        if (EFI_ERROR(status) || chunk_size == 0U) {
            break;
        }
        total_size += chunk_size;
    }

    (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
    if (EFI_ERROR(status) || total_size != buffer_capacity) {
        debug_write("STARSTRUCK UEFI: configured kernel read failed or file size changed\r\n");
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, image);
        return EFI_LOAD_ERROR;
    }

    if (!check_kernel_signature(root, system_table, entry->kernel_path, image, total_size)) {
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, image);
        return EFI_SECURITY_VIOLATION;
    }

    load_result = starstruck_elf64_validate(image, (size_t)total_size, &plan);
    if (load_result != STARSTRUCK_ELF64_OK) {
        debug_write("STARSTRUCK UEFI: ELF64 validation error code: ");
        debug_write_u32((UINT32)load_result);
        debug_write("\r\n");
        debug_write("STARSTRUCK UEFI: configured kernel is not a supported ELF64 image\r\n");
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, image);
        return EFI_LOAD_ERROR;
    }

    load_result = starstruck_elf64_load(
        image,
        (size_t)total_size,
        &plan,
        uefi_allocate_kernel_pages,
        uefi_release_kernel_pages,
        system_table->BootServices,
        &loaded);
    (void)uefi_call_wrapper(
        system_table->BootServices->FreePool, 1, image);
    if (load_result != STARSTRUCK_ELF64_OK) {
        debug_write("STARSTRUCK UEFI: physical kernel segment allocation failed\r\n");
        return EFI_OUT_OF_RESOURCES;
    }

    debug_write("STARSTRUCK UEFI: kernel image segments staged successfully\r\n");
    has_framebuffer = starstruck_gop_capture(
        system_table->BootServices, &framebuffer) ? TRUE : FALSE;
    if (!has_framebuffer)
        debug_write("STARSTRUCK UEFI: GOP unavailable or unsupported; framebuffer omitted\r\n");
    status = prepare_persistent_boot_info(system_table->BootServices, &plan, &loaded,
        loader_ranges, loader_range_count, has_framebuffer ? &framebuffer : NULL,
        has_framebuffer, &artifacts);
    if (EFI_ERROR(status)) {
        console_write(system_table, L"Boot metadata or page-table construction failed; continuing to diagnostics.\r\n");
        debug_write("STARSTRUCK UEFI: boot preparation failed; safe diagnostic fallback\r\n");
        starstruck_elf64_unload(uefi_release_kernel_pages, system_table->BootServices, &loaded);
        return EFI_SUCCESS;
    }

    /* Live mode is the chosen entry's own choice; it only ever adds caution. */
    if (starstruck_config_command_line_has_word(entry->command_line, "live")) {
        artifacts.live_mode = TRUE;
        debug_write("STARSTRUCK UEFI: live mode requested by the boot entry\r\n");
    }

    console_write(system_table, L"Boot metadata and page tables validated. Memory-map ranges: ");
    console_write_number(system_table, artifacts.normalized_count);
    console_write(system_table, L".\r\n");
    console_write(system_table, L"Kernel stack: 64 KiB usable with one unmapped guard page.\r\n");
    console_write(system_table, L"Page-table pages used: ");
    console_write_number(system_table, artifacts.page_table_pages_used);
    console_write(system_table, L".\r\n");

    if (!cpu_supports_nx()) {
        console_write(system_table, L"CPU lacks NX support; kernel handoff cancelled.\r\n");
        release_boot_artifacts(system_table->BootServices, &artifacts);
        starstruck_elf64_unload(uefi_release_kernel_pages, system_table->BootServices, &loaded);
        return EFI_SUCCESS;
    }

    /* Close every file handle before the final memory-map/ExitBootServices sequence. */
    if (root != NULL) {
        status = uefi_call_wrapper(root->Close, 1, root);
        if (EFI_ERROR(status)) {
            console_write(system_table, L"Unable to close the boot volume; kernel handoff cancelled.\r\n");
            release_boot_artifacts(system_table->BootServices, &artifacts);
            starstruck_elf64_unload(uefi_release_kernel_pages, system_table->BootServices, &loaded);
            return EFI_SUCCESS;
        }
        *root_handle = NULL;
        root = NULL;
    }

    status = exit_boot_services_with_retry(image_handle, system_table->BootServices, &artifacts);
    if (EFI_ERROR(status)) {
        console_write(system_table, L"Final firmware memory map failed; returning to diagnostics.\r\n");
        release_boot_artifacts(system_table->BootServices, &artifacts);
        starstruck_elf64_unload(uefi_release_kernel_pages, system_table->BootServices, &loaded);
        return EFI_SUCCESS;
    }

    /* No firmware services or old-stack accesses occur after this call. */
    starstruck_x64_enter_kernel(
        artifacts.page_table_root,
        artifacts.stack_top,
        loaded.entry_point,
        artifacts.boot_info_address);
}

/*
 * The boot menu (docs/architecture/bootloader.md, "Boot menu"). With a
 * graphics screen it is drawn large with the desktop font; without one it
 * falls back to the firmware's text console with the same items.
 */
struct boot_menu_view {
    const struct starstruck_boot_menu *menu;
    struct starstruck_gop_screen screen;
    BOOLEAN graphics;
    UINT32 *strip;
    UINT32 zoom;
    UINT32 small_zoom;
    UINT32 left;
    UINT32 column_width;
    UINT32 title_y;
    UINT32 title_height;
    UINT32 hint_y;
    UINT32 line_height;
    UINT32 small_line_height;
    UINT32 first_item_y;
    UINT32 item_height;
    UINT32 footer_y;
    UINT32 status_y;
    const char *status;
};

static VOID text_append(char *buffer, UINTN capacity, UINTN *length, const char *text)
{
    while (text != NULL && *text != '\0' && *length + 1U < capacity)
        buffer[(*length)++] = *text++;
    buffer[*length] = '\0';
}

static VOID text_append_number(char *buffer, UINTN capacity, UINTN *length, UINTN value)
{
    char digits[21];
    UINTN count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count > 0U && *length + 1U < capacity)
        buffer[(*length)++] = digits[--count];
    buffer[*length] = '\0';
}

static VOID countdown_text(UINTN remaining, char *buffer, UINTN capacity)
{
    UINTN length = 0U;
    buffer[0] = '\0';
    text_append(buffer, capacity, &length, "Starting in ");
    text_append_number(buffer, capacity, &length, remaining);
    text_append(buffer, capacity, &length,
        remaining == 1U ? " second. Press an arrow key to wait." :
                          " seconds. Press an arrow key to wait.");
}

static VOID boot_menu_line(
    struct boot_menu_view *view, UINT32 y, UINT32 height, UINT32 text_x,
    const char *text, UINT32 zoom, UINT32 foreground, UINT32 background)
{
    if (!view->graphics || view->strip == NULL || height == 0U)
        return;
    if (y >= view->screen.height || height > view->screen.height - y)
        return;
    (void)starstruck_boot_menu_draw_text(view->strip, view->column_width, height,
        text_x, text != NULL ? text : "", zoom, foreground, background);
    (void)starstruck_gop_screen_put(&view->screen, view->strip,
        view->left, y, view->column_width, height);
}

static VOID boot_menu_draw_item(struct boot_menu_view *view, UINTN index, BOOLEAN selected)
{
    boot_menu_line(view,
        view->first_item_y + (UINT32)index * view->item_height,
        view->item_height, 16U * view->zoom,
        view->menu->items[index].label, view->zoom,
        selected ? 0xFFFFFFU : STARSTRUCK_BOOT_MENU_TEXT,
        selected ? STARSTRUCK_BOOT_MENU_HIGHLIGHT : STARSTRUCK_BOOT_MENU_BACKGROUND);
}

static VOID boot_menu_draw_footer(
    struct boot_menu_view *view, BOOLEAN counting, UINTN remaining)
{
    char text[128];
    text[0] = '\0';
    if (counting)
        countdown_text(remaining, text, sizeof(text));
    boot_menu_line(view, view->footer_y, view->small_line_height, 0U, text,
        view->small_zoom, STARSTRUCK_BOOT_MENU_DIM_TEXT,
        STARSTRUCK_BOOT_MENU_BACKGROUND);
}

static BOOLEAN boot_menu_open_graphics(
    EFI_SYSTEM_TABLE *system_table, struct boot_menu_view *view)
{
    UINT32 width, height, block_height, strip_height;
    UINTN count = view->menu->count;
    EFI_STATUS status;

    if (!starstruck_gop_screen_open(system_table->BootServices, &view->screen))
        return FALSE;
    width = view->screen.width;
    height = view->screen.height;
    if (width < 320U || height < 240U)
        return FALSE;

    view->zoom = starstruck_boot_menu_zoom(width, height);
    view->small_zoom = (view->zoom + 1U) / 2U;
    view->line_height = starstruck_boot_menu_line_height(view->zoom);
    view->small_line_height = starstruck_boot_menu_line_height(view->small_zoom);
    view->title_height = starstruck_boot_menu_line_height(view->zoom + 1U);
    view->item_height = view->line_height + 12U * view->zoom;
    view->column_width = width - width / 4U;
    if (view->column_width > 560U * view->zoom)
        view->column_width = 560U * view->zoom;
    view->left = (width - view->column_width) / 2U;

    block_height = view->title_height + 8U * view->zoom +
        view->small_line_height + 24U * view->zoom +
        (UINT32)count * view->item_height + 24U * view->zoom +
        2U * view->small_line_height;
    view->title_y = block_height < height ? (height - block_height) / 2U : 0U;
    view->hint_y = view->title_y + view->title_height + 8U * view->zoom;
    view->first_item_y = view->hint_y + view->small_line_height + 24U * view->zoom;
    view->footer_y = view->first_item_y + (UINT32)count * view->item_height +
        24U * view->zoom;
    view->status_y = view->footer_y + view->small_line_height;
    if (view->status_y + view->small_line_height > height)
        return FALSE;

    strip_height = view->title_height > view->item_height ?
        view->title_height : view->item_height;
    status = uefi_call_wrapper(system_table->BootServices->AllocatePool, 3,
        EfiLoaderData,
        (UINTN)view->column_width * strip_height * sizeof(UINT32),
        (VOID **)&view->strip);
    if (EFI_ERROR(status) || view->strip == NULL) {
        view->strip = NULL;
        return FALSE;
    }
    return TRUE;
}

static VOID draw_boot_menu(
    EFI_SYSTEM_TABLE *system_table,
    struct boot_menu_view *view,
    UINTN selected,
    UINTN remaining,
    BOOLEAN show_countdown)
{
    UINTN i;

    if (system_table == NULL || system_table->ConOut == NULL || view == NULL)
        return;

    if (view->graphics) {
        if (!starstruck_gop_screen_fill(&view->screen, 0U, 0U,
                view->screen.width, view->screen.height,
                STARSTRUCK_BOOT_MENU_BACKGROUND)) {
            view->graphics = FALSE;
        } else {
            boot_menu_line(view, view->title_y, view->title_height, 0U,
                "StarstruckOS", view->zoom + 1U, STARSTRUCK_BOOT_MENU_TEXT,
                STARSTRUCK_BOOT_MENU_BACKGROUND);
            boot_menu_line(view, view->hint_y, view->small_line_height, 0U,
                "Choose with the arrow keys, then press Enter.",
                view->small_zoom, STARSTRUCK_BOOT_MENU_DIM_TEXT,
                STARSTRUCK_BOOT_MENU_BACKGROUND);
            for (i = 0U; i < view->menu->count; ++i)
                boot_menu_draw_item(view, i, i == selected);
            boot_menu_draw_footer(view, show_countdown, remaining);
            boot_menu_line(view, view->status_y, view->small_line_height, 0U,
                view->status, view->small_zoom, STARSTRUCK_BOOT_MENU_WARNING,
                STARSTRUCK_BOOT_MENU_BACKGROUND);
            return;
        }
    }

    (void)uefi_call_wrapper(
        system_table->ConOut->ClearScreen,
        1,
        system_table->ConOut);

    console_write(system_table, L"StarstruckOS\r\n");
    console_write(system_table, L"Choose with the arrow keys, then press Enter.\r\n\r\n");
    for (i = 0U; i < view->menu->count; ++i) {
        console_write(system_table, i == selected ? L"> " : L"  ");
        console_write_ascii(system_table, view->menu->items[i].label);
        console_write(system_table, L"\r\n");
    }
    console_write(system_table, L"\r\n");
    if (show_countdown) {
        char text[128];
        countdown_text(remaining, text, sizeof(text));
        console_write_ascii(system_table, text);
        console_write(system_table, L"\r\n");
    }
    if (view->status != NULL) {
        console_write_ascii(system_table, view->status);
        console_write(system_table, L"\r\n");
    }
}

static VOID stop_timer(EFI_SYSTEM_TABLE *system_table, EFI_EVENT *timer_event)
{
    if (*timer_event == NULL)
        return;
    (void)uefi_call_wrapper(
        system_table->BootServices->SetTimer,
        3,
        *timer_event,
        TimerCancel,
        0);
    (void)uefi_call_wrapper(
        system_table->BootServices->CloseEvent,
        1,
        *timer_event);
    *timer_event = NULL;
}

/*
 * Shows the menu until an item is chosen. *by_timeout is TRUE when the
 * countdown, Esc or a failed menu chose the default item for the user.
 * Pressing an arrow key stops the countdown so the user has time to read.
 */
static EFI_STATUS show_boot_menu(
    EFI_SYSTEM_TABLE *system_table,
    const struct starstruck_boot_menu *menu,
    UINTN timeout,
    const char *status_text,
    UINTN *selected_item,
    BOOLEAN *by_timeout)
{
    EFI_STATUS status;
    EFI_EVENT timer_event = NULL;
    EFI_EVENT events[2];
    UINTN event_count = 1U;
    UINTN selected;
    UINTN remaining = timeout;
    struct boot_menu_view view;

    if (system_table == NULL || system_table->BootServices == NULL ||
        system_table->ConIn == NULL || selected_item == NULL ||
        by_timeout == NULL || menu == NULL || menu->count == 0U ||
        menu->default_item >= menu->count) {
        return EFI_UNSUPPORTED;
    }
    selected = menu->default_item;
    *by_timeout = FALSE;

    if (timeout > 0U) {
        status = uefi_call_wrapper(
            system_table->BootServices->CreateEvent,
            5,
            EVT_TIMER,
            0,
            NULL,
            NULL,
            &timer_event);
        if (EFI_ERROR(status) || timer_event == NULL) {
            return EFI_UNSUPPORTED;
        }

        status = uefi_call_wrapper(
            system_table->BootServices->SetTimer,
            3,
            timer_event,
            TimerPeriodic,
            10000000U);
        if (EFI_ERROR(status)) {
            (void)uefi_call_wrapper(
                system_table->BootServices->CloseEvent,
                1,
                timer_event);
            return status;
        }
        event_count = 2U;
    }

    events[0] = system_table->ConIn->WaitForKey;
    if (event_count == 2U) {
        events[1] = timer_event;
    }

    view.menu = menu;
    view.strip = NULL;
    view.status = status_text;
    view.graphics = boot_menu_open_graphics(system_table, &view);
    if (system_table->ConOut != NULL)
        (void)uefi_call_wrapper(system_table->ConOut->EnableCursor, 2,
            system_table->ConOut, FALSE);
    if (view.graphics) {
        debug_write("STARSTRUCK UEFI: boot menu drawn with graphics; text zoom ");
        debug_write_u32(view.zoom);
        debug_write("\r\n");
    } else {
        debug_write("STARSTRUCK UEFI: boot menu drawn on the text console\r\n");
    }

    draw_boot_menu(system_table, &view, selected, remaining, event_count == 2U);
    debug_write("STARSTRUCK UEFI: boot menu displayed\r\n");

    for (;;) {
        UINTN event_index = 0U;

        status = uefi_call_wrapper(
            system_table->BootServices->WaitForEvent,
            3,
            event_count,
            events,
            &event_index);
        if (EFI_ERROR(status)) {
            break;
        }

        if (event_count == 2U && event_index == 1U) {
            if (remaining > 0U) {
                --remaining;
            }
            if (remaining == 0U) {
                selected = menu->default_item;
                *by_timeout = TRUE;
                debug_write("STARSTRUCK UEFI: boot menu timeout; default entry selected\r\n");
                status = EFI_SUCCESS;
                break;
            }
            if (view.graphics)
                boot_menu_draw_footer(&view, TRUE, remaining);
            else
                draw_boot_menu(system_table, &view, selected, remaining, TRUE);
            continue;
        }

        {
            EFI_INPUT_KEY key;
            UINTN previous = selected;
            status = uefi_call_wrapper(
                system_table->ConIn->ReadKeyStroke,
                2,
                system_table->ConIn,
                &key);
            if (EFI_ERROR(status)) {
                continue;
            }

            if (key.ScanCode == SCAN_UP || key.ScanCode == SCAN_DOWN) {
                BOOLEAN was_counting = event_count == 2U;
                if (key.ScanCode == SCAN_UP)
                    selected = selected == 0U ? menu->count - 1U : selected - 1U;
                else
                    selected = (selected + 1U) % menu->count;
                if (was_counting) {
                    stop_timer(system_table, &timer_event);
                    event_count = 1U;
                    debug_write("STARSTRUCK UEFI: boot menu countdown stopped by a key press\r\n");
                }
                if (view.graphics) {
                    boot_menu_draw_item(&view, previous, FALSE);
                    boot_menu_draw_item(&view, selected, TRUE);
                    if (was_counting)
                        boot_menu_draw_footer(&view, FALSE, 0U);
                } else {
                    draw_boot_menu(system_table, &view, selected, remaining, FALSE);
                }
            } else if (key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
                status = EFI_SUCCESS;
                break;
            } else if (key.ScanCode == SCAN_ESC) {
                selected = menu->default_item;
                *by_timeout = TRUE;
                status = EFI_SUCCESS;
                break;
            }
        }
    }

    stop_timer(system_table, &timer_event);
    if (view.strip != NULL) {
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, view.strip);
    }
    /* Later loader messages start on a clean screen, not over the menu. */
    if (system_table->ConOut != NULL)
        (void)uefi_call_wrapper(system_table->ConOut->ClearScreen, 1,
            system_table->ConOut);

    if (EFI_ERROR(status)) {
        return status;
    }

    *selected_item = selected;
    if (menu->items[selected].action == STARSTRUCK_BOOT_MENU_RESTART) {
        debug_write("STARSTRUCK UEFI: reboot entry selected\r\n");
    } else if (menu->items[selected].action == STARSTRUCK_BOOT_MENU_SHUT_DOWN) {
        debug_write("STARSTRUCK UEFI: power-off entry selected\r\n");
    } else {
        debug_write("STARSTRUCK UEFI: start entry selected: ");
        debug_write(menu->items[selected].label);
        debug_write("\r\n");
    }
    return EFI_SUCCESS;
}

EFI_STATUS efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table)
{
    EFI_STATUS status;
    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *filesystem = NULL;
    EFI_FILE_HANDLE root = NULL;
    EFI_FILE_HANDLE config = NULL;
    CHAR8 config_buffer[STARSTRUCK_CONFIG_MAX_SIZE + 1U];
    UINTN config_size = STARSTRUCK_CONFIG_MAX_SIZE + 1U;
    UINTN timeout = STARSTRUCK_CONFIG_DEFAULT_TIMEOUT;
    UINTN selected_item = 0U;
    BOOLEAN by_timeout = FALSE;
    enum starstruck_boot_menu_action action = STARSTRUCK_BOOT_MENU_START;
    struct starstruck_boot_menu menu;
    const struct starstruck_boot_config *menu_config = NULL;
    const char *menu_status = NULL;
    char menu_status_text[128];
    UINTN menu_timeout;
    struct starstruck_boot_config parsed_config;
    BOOLEAN config_valid = FALSE;
    struct starstruck_x64_map_range loader_sections[STARSTRUCK_PE_MAX_SECTIONS];
    size_t loader_section_count = 0U;

    InitializeLib(image_handle, system_table);
    debug_write("STARSTRUCK UEFI: application entered\r\n");
    console_write(system_table, L"StarstruckOS UEFI application started.\r\n");

    if (system_table == NULL || system_table->BootServices == NULL) {
        debug_write("STARSTRUCK UEFI: firmware boot services unavailable\r\n");
        return EFI_UNSUPPORTED;
    }

    status = uefi_call_wrapper(
        system_table->BootServices->HandleProtocol,
        3,
        image_handle,
        &LoadedImageProtocol,
        (VOID **)&loaded_image);
    if (EFI_ERROR(status) || loaded_image == NULL) {
        debug_write("STARSTRUCK UEFI: cannot locate loaded-image protocol\r\n");
        console_write(system_table, L"Unable to identify the boot image.\r\n");
        return EFI_LOAD_ERROR;
    }

    if (loaded_image->ImageBase != NULL &&
        loaded_image->ImageSize <= (UINT64)(~(size_t)0) &&
        starstruck_pe_sections_parse(
            loaded_image->ImageBase,
            (size_t)loaded_image->ImageSize,
            (uint64_t)(UINTN)loaded_image->ImageBase,
            loader_sections,
            STARSTRUCK_PE_MAX_SECTIONS,
            &loader_section_count) == STARSTRUCK_PE_SECTIONS_OK) {
        debug_write("STARSTRUCK UEFI: loaded PE image sections parsed\r\n");
        console_write(system_table, L"UEFI loader image sections validated: ");
        console_write_number(system_table, (UINTN)loader_section_count);
        console_write(system_table, L" page ranges.\r\n");
    } else {
        debug_write("STARSTRUCK UEFI: loaded PE image section map unavailable; handoff remains disabled\r\n");
    }

    status = uefi_call_wrapper(
        system_table->BootServices->HandleProtocol,
        3,
        loaded_image->DeviceHandle,
        &FileSystemProtocol,
        (VOID **)&filesystem);
    if (EFI_ERROR(status) || filesystem == NULL) {
        debug_write("STARSTRUCK UEFI: boot volume filesystem unavailable\r\n");
        console_write(system_table, L"Boot volume filesystem unavailable.\r\n");
        return EFI_UNSUPPORTED;
    }

    status = uefi_call_wrapper(filesystem->OpenVolume, 2, filesystem, &root);
    if (EFI_ERROR(status) || root == NULL) {
        debug_write("STARSTRUCK UEFI: cannot open boot volume\r\n");
        console_write(system_table, L"Unable to open the boot volume.\r\n");
        return EFI_DEVICE_ERROR;
    }

    status = uefi_call_wrapper(
        root->Open,
        5,
        root,
        &config,
        STARSTRUCK_CONFIG_PATH,
        EFI_FILE_MODE_READ,
        0);
    if (EFI_ERROR(status) || config == NULL) {
        debug_write("STARSTRUCK UEFI: configuration not found; defaults selected\r\n");
        console_write(system_table, L"Boot configuration not found; using safe defaults.\r\n");
    } else {
        status = uefi_call_wrapper(config->Read, 3, config, &config_size, config_buffer);
        if (EFI_ERROR(status) || config_size > STARSTRUCK_CONFIG_MAX_SIZE) {
            debug_write("STARSTRUCK UEFI: configuration exceeds size limit or read failed\r\n");
            console_write(system_table, L"Boot configuration is invalid or too large; defaults selected.\r\n");
        } else {
            config_buffer[config_size] = '\0';
            debug_write("STARSTRUCK UEFI: bounded configuration read successfully\r\n");
            if (starstruck_config_parse(
                    (const char *)config_buffer,
                    (size_t)config_size,
                    &parsed_config) == STARSTRUCK_CONFIG_OK) {
                timeout = (UINTN)parsed_config.timeout;
                config_valid = TRUE;
                debug_write("STARSTRUCK UEFI: configuration parsed successfully\r\n");
                console_write(system_table, L"Boot configuration validated successfully.\r\n");
            } else {
                debug_write("STARSTRUCK UEFI: configuration invalid; safe defaults selected\r\n");
                console_write(system_table, L"Boot configuration invalid; using safe defaults.\r\n");
            }
        }
        (void)uefi_call_wrapper(config->Close, 1, config);
    }

    if (config_valid)
        menu_config = &parsed_config;
    if (!starstruck_boot_menu_build(menu_config, &menu)) {
        menu_config = NULL;
        (void)starstruck_boot_menu_build(NULL, &menu);
    }
    debug_write("STARSTRUCK UEFI: boot menu lists ");
    debug_write_u32((UINT32)(menu.count - 2U));
    debug_write(" start entries\r\n");

    menu_timeout = timeout;
    for (;;) {
        EFI_STATUS stage_status;
        const struct starstruck_boot_menu_item *item;
        UINTN length = 0U;

        status = show_boot_menu(system_table, &menu, menu_timeout, menu_status,
            &selected_item, &by_timeout);
        if (EFI_ERROR(status)) {
            debug_write("STARSTRUCK UEFI: menu input unavailable; safe diagnostic default selected\r\n");
            selected_item = menu.default_item;
            by_timeout = TRUE;
        }
        item = &menu.items[selected_item];
        action = item->action;
        if (action != STARSTRUCK_BOOT_MENU_START || menu_config == NULL || root == NULL)
            break;

        stage_status = stage_default_kernel(
            image_handle,
            &root,
            system_table,
            &menu_config->entries[item->entry],
            loader_sections, loader_section_count);
        if (!EFI_ERROR(stage_status))
            break;
        console_write(system_table, L"Kernel staging failed; continuing to diagnostics.\r\n");
        debug_write("STARSTRUCK UEFI: kernel staging failed; diagnostic fallback selected\r\n");
        /* Automatic starts keep the old fallback; a hand-picked one goes back. */
        if (by_timeout || root == NULL)
            break;
        text_append(menu_status_text, sizeof(menu_status_text), &length, item->label);
        text_append(menu_status_text, sizeof(menu_status_text), &length,
            stage_status == EFI_NOT_FOUND ?
                " is not installed on this computer yet." :
                " could not start.");
        menu_status = menu_status_text;
        menu_timeout = 0U;
        debug_write("STARSTRUCK UEFI: chosen entry did not start; back to the boot menu\r\n");
    }

    if (root != NULL) {
        (void)uefi_call_wrapper(root->Close, 1, root);
    }

    if (action == STARSTRUCK_BOOT_MENU_RESTART) {
        console_write(system_table, L"Restarting computer.\r\n");
        (void)uefi_call_wrapper(
            system_table->RuntimeServices->ResetSystem,
            4,
            EfiResetCold,
            EFI_SUCCESS,
            0,
            NULL);
        return EFI_DEVICE_ERROR;
    }

    if (action == STARSTRUCK_BOOT_MENU_SHUT_DOWN) {
        console_write(system_table, L"Powering off computer.\r\n");
        (void)uefi_call_wrapper(
            system_table->RuntimeServices->ResetSystem,
            4,
            EfiResetShutdown,
            EFI_SUCCESS,
            0,
            NULL);
        return EFI_DEVICE_ERROR;
    }

    console_write(system_table, L"StarstruckOS UEFI diagnostic foundation test complete.\r\n");
    debug_write("STARSTRUCK UEFI: foundation milestone complete\r\n");
    (void)uefi_call_wrapper(system_table->BootServices->Stall, 1, 10000000U);
    return EFI_SUCCESS;
}
