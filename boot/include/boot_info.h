#ifndef STARSTRUCK_BOOT_INFO_H
#define STARSTRUCK_BOOT_INFO_H

/*
 * StarstruckOS bootloader-to-kernel handoff ABI.
 *
 * Version 2 added a pointer to a separately versioned recovery handoff record.
 * Version 3 adds the reserved physical-frame metadata region and capacity.
 * Version 4 adds the physical range of the live, guarded kernel bootstrap stack.
 * All address fields are physical addresses. Memory-map entries are normalized
 * StarstruckOS entries, not raw firmware descriptors.
 *
 * The bootloader zero-initializes all structures and sets their sizes.
 * The kernel validates versions, sizes, counts, and every referenced range
 * before reading memory. The recovery record is optional on ordinary boots.
 */

#include <stdint.h>

#define STARSTRUCK_BOOT_INFO_VERSION 5u
/*
 * Bytes per frame record in the frame-metadata region (boot-info v5).
 * frame_metadata_capacity * this value must fit in frame_metadata_size.
 * v4 and earlier used 8-byte records.
 */
#define STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE 4u
#define STARSTRUCK_RECOVERY_INFO_VERSION 1u

#define STARSTRUCK_BOOT_FLAG_UEFI          (1u << 0)
#define STARSTRUCK_BOOT_FLAG_SECURE_BOOT   (1u << 1)
#define STARSTRUCK_BOOT_FLAG_FRAMEBUFFER   (1u << 2)
#define STARSTRUCK_BOOT_FLAG_ACPI          (1u << 3)
#define STARSTRUCK_BOOT_FLAG_SMBIOS        (1u << 4)
#define STARSTRUCK_BOOT_FLAG_INITRD        (1u << 5)
#define STARSTRUCK_BOOT_FLAG_RECOVERY      (1u << 6)
#define STARSTRUCK_BOOT_FLAG_CRASH_RECORD  (1u << 7)
/*
 * Live mode: the chosen boot entry's command line has the word "live" (the
 * live disc image sets it). The kernel and every area must then leave the
 * PC's disks and the boot medium untouched. Added without a version bump:
 * a kernel that does not know the bit ignores it. See
 * docs/architecture/live-image.md.
 */
#define STARSTRUCK_BOOT_FLAG_LIVE          (1u << 8)

enum starstruck_boot_mode {
    STARSTRUCK_BOOT_MODE_UNKNOWN = 0,
    STARSTRUCK_BOOT_MODE_LEGACY_BIOS = 1,
    STARSTRUCK_BOOT_MODE_UEFI = 2
};

enum starstruck_boot_reason {
    STARSTRUCK_BOOT_REASON_NORMAL = 0,
    STARSTRUCK_BOOT_REASON_USER_REQUEST = 1,
    STARSTRUCK_BOOT_REASON_FAILED_ATTEMPTS = 2,
    STARSTRUCK_BOOT_REASON_KERNEL_PANIC = 3,
    STARSTRUCK_BOOT_REASON_WATCHDOG = 4,
    STARSTRUCK_BOOT_REASON_BOOT_IMAGE_INVALID = 5,
    STARSTRUCK_BOOT_REASON_UPDATE_ROLLBACK = 6
};

#define STARSTRUCK_RECOVERY_FLAG_CPU_INFERENCE       (1u << 0)
#define STARSTRUCK_RECOVERY_FLAG_GPU_CANDIDATE       (1u << 1)
#define STARSTRUCK_RECOVERY_FLAG_EXTERNAL_MEDIA      (1u << 2)
#define STARSTRUCK_RECOVERY_FLAG_NETWORK_AVAILABLE   (1u << 3)
#define STARSTRUCK_RECOVERY_FLAG_CRASH_DATA_VALID    (1u << 4)

enum starstruck_memory_type {
    STARSTRUCK_MEMORY_USABLE = 1,
    STARSTRUCK_MEMORY_RESERVED = 2,
    STARSTRUCK_MEMORY_ACPI_RECLAIMABLE = 3,
    STARSTRUCK_MEMORY_ACPI_NVS = 4,
    STARSTRUCK_MEMORY_BAD = 5,
    /*
     * UEFI boot-services code/data at or above 1 MiB. Nothing in it is live
     * after ExitBootServices, so the kernel's physical allocator manages it
     * like USABLE memory. Loader allocations stay RESERVED.
     */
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

/*
 * Separate, versioned recovery metadata. The bootloader supplies a physical
 * pointer and exact byte size in starstruck_boot_info. The crash record and
 * previous-image ranges are untrusted input and must be validated.
 */
struct starstruck_recovery_info {
    uint32_t version;
    uint32_t structure_size;
    uint32_t boot_reason;
    uint32_t boot_attempt_count;
    uint32_t flags;
    uint32_t reserved0;

    uint64_t crash_record_physical_address;
    uint64_t crash_record_size;

    uint64_t last_known_good_image_physical_base;
    uint64_t last_known_good_image_size;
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

    uint64_t recovery_info_physical_address;
    uint32_t recovery_info_size;
    uint32_t reserved1;
    uint64_t frame_metadata_physical_base;
    uint64_t frame_metadata_size;
    uint64_t frame_metadata_capacity;
    uint64_t kernel_stack_physical_base;
    uint64_t kernel_stack_size;
};

#endif /* STARSTRUCK_BOOT_INFO_H */
