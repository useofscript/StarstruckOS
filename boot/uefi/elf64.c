#include "elf64.h"

#define ELF_HEADER_SIZE 64U
#define ELF_PROGRAM_HEADER_SIZE 56U
#define ELF_MAX_PROGRAM_HEADERS 64U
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

static int is_power_of_two(uint64_t value)
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

int starstruck_elf64_validate(
    const void *image,
    size_t image_size,
    struct starstruck_elf64_plan *plan)
{
    const uint8_t *bytes = (const uint8_t *)image;
    uint64_t program_offset;
    uint16_t program_entry_size;
    uint16_t program_count;
    uint16_t index;
    int entry_is_executable = 0;

    if (image == NULL || plan == NULL) {
        return STARSTRUCK_ELF64_ERROR_ARGUMENT;
    }
    {
        size_t i;
        uint8_t *output = (uint8_t *)plan;
        for (i = 0; i < sizeof(*plan); ++i) {
            output[i] = 0U;
        }
    }
    if (image_size < ELF_HEADER_SIZE ||
        image_size > STARSTRUCK_ELF64_MAX_IMAGE_SIZE) {
        return STARSTRUCK_ELF64_ERROR_SIZE;
    }

    if (bytes[0] != 0x7fU || bytes[1] != 'E' ||
        bytes[2] != 'L' || bytes[3] != 'F' ||
        bytes[4] != 2U || bytes[5] != 1U || bytes[6] != 1U) {
        return STARSTRUCK_ELF64_ERROR_FORMAT;
    }
    if (read_u16(bytes + 16U) != 2U ||
        read_u16(bytes + 18U) != 62U ||
        read_u32(bytes + 20U) != 1U ||
        read_u16(bytes + 52U) != ELF_HEADER_SIZE) {
        return STARSTRUCK_ELF64_ERROR_FORMAT;
    }

    plan->entry_point = read_u64(bytes + 24U);
    program_offset = read_u64(bytes + 32U);
    program_entry_size = read_u16(bytes + 54U);
    program_count = read_u16(bytes + 56U);

    if (program_entry_size != ELF_PROGRAM_HEADER_SIZE ||
        program_count == 0U || program_count > ELF_MAX_PROGRAM_HEADERS ||
        !range_inside(program_offset,
                      (uint64_t)program_entry_size * program_count,
                      (uint64_t)image_size)) {
        return STARSTRUCK_ELF64_ERROR_HEADER;
    }

    for (index = 0; index < program_count; ++index) {
        const uint8_t *header = bytes + (size_t)program_offset +
                                (size_t)index * ELF_PROGRAM_HEADER_SIZE;
        uint32_t type = read_u32(header);
        uint32_t flags = read_u32(header + 4U);
        uint64_t offset = read_u64(header + 8U);
        uint64_t virtual_address = read_u64(header + 16U);
        uint64_t physical_address = read_u64(header + 24U);
        uint64_t file_size = read_u64(header + 32U);
        uint64_t memory_size = read_u64(header + 40U);
        uint64_t alignment = read_u64(header + 48U);
        uint64_t end_address;
        uint32_t prior;

        if (type == PT_NULL || type == PT_NOTE || type == PT_GNU_STACK) {
            continue;
        }
        if (type != PT_LOAD) {
            return STARSTRUCK_ELF64_ERROR_SEGMENT;
        }
        if (plan->segment_count >= STARSTRUCK_ELF64_MAX_SEGMENTS) {
            return STARSTRUCK_ELF64_ERROR_LIMIT;
        }
        if (memory_size == 0U || file_size > memory_size ||
            !range_inside(offset, file_size, (uint64_t)image_size) ||
            (flags & ~(PF_R | PF_W | PF_X)) != 0U ||
            (flags & (PF_W | PF_X)) == (PF_W | PF_X) ||
            physical_address < STARSTRUCK_ELF64_MIN_PHYSICAL ||
            physical_address >= STARSTRUCK_ELF64_MAX_PHYSICAL ||
            memory_size > STARSTRUCK_ELF64_MAX_PHYSICAL - physical_address ||
            virtual_address != physical_address) {
            return STARSTRUCK_ELF64_ERROR_SEGMENT;
        }
        end_address = physical_address + memory_size;
        if (alignment > 1U &&
            (!is_power_of_two(alignment) ||
             (offset & (alignment - 1U)) !=
             (physical_address & (alignment - 1U)))) {
            return STARSTRUCK_ELF64_ERROR_SEGMENT;
        }
        if ((flags & PF_X) != 0U &&
            plan->entry_point >= physical_address &&
            plan->entry_point < end_address) {
            entry_is_executable = 1;
        }
        for (prior = 0; prior < plan->segment_count; ++prior) {
            const struct starstruck_elf64_segment *existing =
                &plan->segments[prior];
            uint64_t existing_end = existing->physical_address + existing->memory_size;
            if (physical_address < existing_end &&
                existing->physical_address < end_address) {
                return STARSTRUCK_ELF64_ERROR_OVERLAP;
            }
        }

        plan->segments[plan->segment_count].file_offset = offset;
        plan->segments[plan->segment_count].physical_address = physical_address;
        plan->segments[plan->segment_count].file_size = file_size;
        plan->segments[plan->segment_count].memory_size = memory_size;
        plan->segments[plan->segment_count].alignment = alignment;
        plan->segments[plan->segment_count].flags = flags;
        ++plan->segment_count;
    }

    if (plan->segment_count == 0U || !entry_is_executable) {
        return STARSTRUCK_ELF64_ERROR_ENTRY;
    }
    plan->image_size = (uint64_t)image_size;
    return STARSTRUCK_ELF64_OK;
}
