#include "user_elf.h"
#include "user_process.h"

#include <stddef.h>
#include <stdint.h>

#define ELF_HEADER_SIZE 64U
#define ELF_PROGRAM_HEADER_SIZE 56U
#define PT_NULL 0U
#define PT_LOAD 1U
#define PT_NOTE 4U
#define PT_GNU_STACK 0x6474e551U
#define PF_X 1U
#define PF_W 2U
#define PF_R 4U

static uint16_t read_u16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t read_u32(const uint8_t *data)
{
    return (uint32_t)data[0] |
        ((uint32_t)data[1] << 8) |
        ((uint32_t)data[2] << 16) |
        ((uint32_t)data[3] << 24);
}

static uint64_t read_u64(const uint8_t *data)
{
    return (uint64_t)read_u32(data) |
        ((uint64_t)read_u32(data + 4U) << 32);
}

static int range_inside(uint64_t offset, uint64_t length, uint64_t total)
{
    return offset <= total && length <= total - offset;
}

static int power_of_two(uint64_t value)
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

static void clear_bytes(void *destination, size_t length)
{
    volatile uint8_t *bytes = (volatile uint8_t *)destination;
    size_t i;
    for (i = 0U; i < length; ++i)
        bytes[i] = 0U;
}

int starstruck_x64_user_elf_validate(
    const void *image,
    size_t image_size,
    struct starstruck_x64_user_elf_plan *plan)
{
    const uint8_t *bytes = (const uint8_t *)image;
    uint64_t program_offset;
    uint16_t program_entry_size, program_count, index;
    int entry_is_executable = 0;
    uint64_t total_memory = 0U, total_pages = 0U;

    if (image == NULL || plan == NULL)
        return STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT;
    clear_bytes(plan, sizeof(*plan));
    if (image_size < ELF_HEADER_SIZE ||
        image_size > STARSTRUCK_X64_USER_ELF_MAX_IMAGE_SIZE)
        return STARSTRUCK_X64_USER_ELF_ERROR_SIZE;

    if (bytes[0] != 0x7fU || bytes[1] != 'E' ||
        bytes[2] != 'L' || bytes[3] != 'F' ||
        bytes[4] != 2U || bytes[5] != 1U || bytes[6] != 1U)
        return STARSTRUCK_X64_USER_ELF_ERROR_FORMAT;
    if (read_u16(bytes + 16U) != 2U ||
        read_u16(bytes + 18U) != 62U ||
        read_u32(bytes + 20U) != 1U ||
        read_u16(bytes + 52U) != ELF_HEADER_SIZE)
        return STARSTRUCK_X64_USER_ELF_ERROR_FORMAT;

    plan->entry_point = read_u64(bytes + 24U);
    program_offset = read_u64(bytes + 32U);
    program_entry_size = read_u16(bytes + 54U);
    program_count = read_u16(bytes + 56U);
    if (program_entry_size != ELF_PROGRAM_HEADER_SIZE ||
        program_count == 0U ||
        program_count > STARSTRUCK_X64_USER_ELF_MAX_PROGRAM_HEADERS ||
        program_offset < ELF_HEADER_SIZE ||
        !range_inside(program_offset,
            (uint64_t)program_entry_size * program_count,
            (uint64_t)image_size))
        return STARSTRUCK_X64_USER_ELF_ERROR_HEADER;

    for (index = 0U; index < program_count; ++index) {
        const uint8_t *header = bytes + (size_t)program_offset +
            (size_t)index * ELF_PROGRAM_HEADER_SIZE;
        uint32_t type = read_u32(header);
        uint32_t flags = read_u32(header + 4U);
        uint64_t offset = read_u64(header + 8U);
        uint64_t virtual_address = read_u64(header + 16U);
        uint64_t file_size = read_u64(header + 32U);
        uint64_t memory_size = read_u64(header + 40U);
        uint64_t alignment = read_u64(header + 48U);
        uint64_t end_address, page_end, page_base, page_count;
        uint32_t prior;

        if (type == PT_NULL || type == PT_NOTE)
            continue;
        if (type == PT_GNU_STACK) {
            if ((flags & PF_X) != 0U)
                return STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT;
            continue;
        }
        if (type != PT_LOAD)
            return STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT;
        if (plan->segment_count >= STARSTRUCK_X64_USER_ELF_MAX_SEGMENTS)
            return STARSTRUCK_X64_USER_ELF_ERROR_LIMIT;
        if (memory_size == 0U || file_size > memory_size ||
            !range_inside(offset, file_size, (uint64_t)image_size) ||
            (flags & ~(PF_R | PF_W | PF_X)) != 0U ||
            (flags & PF_R) == 0U ||
            (flags & (PF_W | PF_X)) == (PF_W | PF_X) ||
            virtual_address < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
            virtual_address >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
            memory_size > UINT64_MAX - virtual_address)
            return STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT;

        end_address = virtual_address + memory_size;
        if (end_address > STARSTRUCK_ADDRESS_SPACE_USER_LIMIT)
            return STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS;
        if (alignment > 1U &&
            (!power_of_two(alignment) ||
             (offset & (alignment - 1U)) !=
                (virtual_address & (alignment - 1U))))
            return STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT;

        page_base = virtual_address &
            ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
        if (end_address > UINT64_MAX - (STARSTRUCK_VMM_PAGE_SIZE - 1U))
            return STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS;
        page_end = (end_address + STARSTRUCK_VMM_PAGE_SIZE - 1U) &
            ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
        if (page_end <= page_base)
            return STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS;
        page_count = (page_end - page_base) / STARSTRUCK_VMM_PAGE_SIZE;
        /* Keep the fixed process stack and its guard page exclusively reserved. */
        if (page_base < STARSTRUCK_X64_USER_STACK_TOP &&
            STARSTRUCK_X64_USER_STACK_GUARD < page_end)
            return STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS;
        if (page_count > STARSTRUCK_X64_USER_ELF_MAX_PAGES - total_pages ||
            memory_size > STARSTRUCK_X64_USER_ELF_MAX_MEMORY_SIZE - total_memory)
            return STARSTRUCK_X64_USER_ELF_ERROR_LIMIT;

        if ((flags & PF_X) != 0U &&
            plan->entry_point >= virtual_address &&
            plan->entry_point < end_address)
            entry_is_executable = 1;

        for (prior = 0U; prior < plan->segment_count; ++prior) {
            const struct starstruck_x64_user_elf_segment *existing =
                &plan->segments[prior];
            uint64_t existing_end = existing->page_base +
                existing->page_count * STARSTRUCK_VMM_PAGE_SIZE;
            if (page_base < existing_end && existing->page_base < page_end)
                return STARSTRUCK_X64_USER_ELF_ERROR_OVERLAP;
        }

        total_memory += memory_size;
        total_pages += page_count;
        plan->segments[plan->segment_count].file_offset = offset;
        plan->segments[plan->segment_count].virtual_address = virtual_address;
        plan->segments[plan->segment_count].file_size = file_size;
        plan->segments[plan->segment_count].memory_size = memory_size;
        plan->segments[plan->segment_count].page_base = page_base;
        plan->segments[plan->segment_count].page_count = page_count;
        plan->segments[plan->segment_count].flags = flags;
        ++plan->segment_count;
    }

    if (plan->segment_count == 0U || !entry_is_executable)
        return STARSTRUCK_X64_USER_ELF_ERROR_ENTRY;
    plan->image_size = (uint64_t)image_size;
    plan->total_memory_size = total_memory;
    plan->total_page_count = total_pages;
    return STARSTRUCK_X64_USER_ELF_OK;
}

int starstruck_x64_user_elf_load(
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size,
    uint64_t *entry_point_out)
{
    struct starstruck_x64_user_elf_plan plan;
    uint64_t allocated_pages[STARSTRUCK_X64_USER_ELF_MAX_PAGES];
    const uint8_t *bytes = (const uint8_t *)image;
    uint64_t allocated_count = 0U;
    uint32_t segment_index;

    if (entry_point_out == NULL)
        return STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT;
    *entry_point_out = 0U;
    if (address_space == NULL ||
        !starstruck_address_space_validate(address_space) ||
        address_space->execution_bindings != 0U)
        return STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT;

    {
        int result = starstruck_x64_user_elf_validate(
            image, image_size, &plan);
        if (result != STARSTRUCK_X64_USER_ELF_OK)
            return result;
    }

    for (segment_index = 0U;
         segment_index < plan.segment_count;
         ++segment_index) {
        const struct starstruck_x64_user_elf_segment *segment =
            &plan.segments[segment_index];
        uint64_t page_index;

        for (page_index = 0U; page_index < segment->page_count; ++page_index) {
            uint64_t virtual_address = segment->page_base +
                page_index * STARSTRUCK_VMM_PAGE_SIZE;
            uint64_t physical_address;
            if (!starstruck_address_space_allocate_user_page(
                    address_space, virtual_address, &physical_address))
                goto rollback;
            allocated_pages[allocated_count++] = virtual_address;
        }

        if (segment->file_size != 0U &&
            !starstruck_address_space_copy_to_user(
                address_space, segment->virtual_address,
                bytes + (size_t)segment->file_offset,
                (size_t)segment->file_size))
            goto rollback;
    }

    for (segment_index = 0U;
         segment_index < plan.segment_count;
         ++segment_index) {
        const struct starstruck_x64_user_elf_segment *segment =
            &plan.segments[segment_index];
        uint32_t access;
        uint64_t page_index;

        if ((segment->flags & PF_W) != 0U)
            continue;
        access = STARSTRUCK_VMM_USER_ACCESS_READ;
        if ((segment->flags & PF_X) != 0U)
            access |= STARSTRUCK_VMM_USER_ACCESS_EXECUTE;
        for (page_index = 0U; page_index < segment->page_count; ++page_index) {
            uint64_t virtual_address = segment->page_base +
                page_index * STARSTRUCK_VMM_PAGE_SIZE;
            if (!starstruck_address_space_seal_user_page(
                    address_space, virtual_address, access))
                goto rollback;
        }
    }

    *entry_point_out = plan.entry_point;
    return STARSTRUCK_X64_USER_ELF_OK;

rollback:
    while (allocated_count > 0U) {
        uint64_t virtual_address = allocated_pages[--allocated_count];
        if (!starstruck_address_space_unmap_user_page(
                address_space, virtual_address))
            return STARSTRUCK_X64_USER_ELF_ERROR_MEMORY;
    }
    return STARSTRUCK_X64_USER_ELF_ERROR_MEMORY;
}


int starstruck_x64_user_elf_unload(
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size)
{
    struct starstruck_x64_user_elf_plan plan;
    uint64_t page_addresses[STARSTRUCK_X64_USER_ELF_MAX_PAGES];
    uint64_t page_count = 0U;
    uint32_t segment_index;
    int result;

    if (address_space == NULL ||
        !starstruck_address_space_validate(address_space) ||
        address_space->execution_bindings != 0U)
        return STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT;

    result = starstruck_x64_user_elf_validate(image, image_size, &plan);
    if (result != STARSTRUCK_X64_USER_ELF_OK)
        return result;

    for (segment_index = 0U;
         segment_index < plan.segment_count;
         ++segment_index) {
        const struct starstruck_x64_user_elf_segment *segment =
            &plan.segments[segment_index];
        uint64_t page_index;
        for (page_index = 0U; page_index < segment->page_count; ++page_index) {
            if (page_count >= STARSTRUCK_X64_USER_ELF_MAX_PAGES)
                return STARSTRUCK_X64_USER_ELF_ERROR_LIMIT;
            page_addresses[page_count++] = segment->page_base +
                page_index * STARSTRUCK_VMM_PAGE_SIZE;
        }
    }

    if (page_count != plan.total_page_count ||
        !starstruck_address_space_unmap_user_pages(
            address_space, page_addresses, (size_t)page_count))
        return STARSTRUCK_X64_USER_ELF_ERROR_MEMORY;

    return STARSTRUCK_X64_USER_ELF_OK;
}
