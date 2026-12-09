#ifndef STARSTRUCK_BOOT_INFO_H
#define STARSTRUCK_BOOT_INFO_H

/*
 * StarstruckOS bootloader-to-kernel handoff ABI.
 *
 * Version 1 uses fixed-width fields. All address fields are physical
 * addresses unless their names explicitly state otherwise. The memory map
 * uses StarstruckOS-normalized entries, not raw EFI descriptors.
 *
 * The bootloader must zero-initialize the structure and set structure_size.
 * The kernel must validate version and structure_size before reading fields.
 */

#include <stdint.h>

#define STARSTRUCK_BOOT_INFO_VERSION 1u

#define STARSTRUCK_BOOT_FLAG_UEFI          (1u << 0)
#define STARSTRUCK_BOOT_FLAG_SECURE_BOOT   (1u << 1)
#define STARSTRUCK_BOOT_FLAG_FRAMEBUFFER   (1u << 2)
#define STARSTRUCK_BOOT_FLAG_ACPI          (1u << 3)
#define STARSTRUCK_BOOT_FLAG_SMBIOS        (1u << 4)
#define STARSTRUCK_BOOT_FLAG_INITRD        (1u << 5)

enum starstruck_boot_mode {
    STARSTRUCK_BOOT_MODE_UNKNOWN = 0,
    STARSTRUCK_BOOT_MODE_LEGACY_BIOS = 1,
    STARSTRUCK_BOOT_MODE_UEFI = 2
};

enum starstruck_memory_type {
    STARSTRUCK_MEMORY_USABLE = 1,
    STARSTRUCK_MEMORY_RESERVED = 2,
    STARSTRUCK_MEMORY_ACPI_RECLAIMABLE = 3,
    STARSTRUCK_MEMORY_ACPI_NVS = 4,
    STARSTRUCK_MEMORY_BAD = 5,
    STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE = 6,
    STARSTRUCK_MEMORY_KERNEL = 7,
    STARSTRUCK_MEMORY_FRAMEBUFFER = 8
};

enum starstruck_pixel_format {
    STARSTRUCK_PIXEL_FORMAT_UNKNOWN = 0,
    STARSTRUCK_PIXEL_FORMAT_RGBX8 = 1,
    STARSTRUCK_PIXEL_FORMAT_BGRX8 = 2,
    STARSTRUCK_PIXEL_FORMAT_BITMASK = 3
};

struct starstruck_memory_map_entry {
    uint64_t physical_base;
    uint64_t page_count;
    uint32_t type;
    uint32_t attributes;
};

struct starstruck_framebuffer_info {
    uint64_t physical_base;
    uint64_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t pixels_per_scanline;
    uint32_t pixel_format;
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t reserved_mask;
};

struct starstruck_boot_info {
    uint32_t version;
    uint32_t structure_size;
    uint32_t flags;
    uint32_t boot_mode;

    uint64_t kernel_physical_base;
    uint64_t kernel_size;
    uint64_t kernel_entry;

    uint64_t memory_map_physical_address;
    uint32_t memory_map_entry_size;
    uint32_t memory_map_entry_count;

    struct starstruck_framebuffer_info framebuffer;

    uint64_t acpi_rsdp_physical_address;
    uint64_t smbios_entry_physical_address;

    uint64_t initrd_physical_base;
    uint64_t initrd_size;

    uint64_t command_line_physical_address;
    uint32_t command_line_size;
    uint32_t reserved0;

    uint64_t bootloader_name_physical_address;
    uint32_t bootloader_name_size;
    uint32_t bootloader_version;
};

#endif /* STARSTRUCK_BOOT_INFO_H */
