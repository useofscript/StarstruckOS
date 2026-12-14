#ifndef STARSTRUCK_X64_VIRTIO_PROBE_H
#define STARSTRUCK_X64_VIRTIO_PROBE_H

#include <stddef.h>
#include <stdint.h>

/* Virtio PCI discovery implemented in rust/kernel/src/virtio/ffi.rs. */

#define STARSTRUCK_VIRTIO_PROBE_NOT_VIRTIO 0U
#define STARSTRUCK_VIRTIO_PROBE_OK 1U
#define STARSTRUCK_VIRTIO_PROBE_INVALID_LAYOUT 2U
#define STARSTRUCK_VIRTIO_PROBE_BAD_ARGUMENT 3U

#define STARSTRUCK_VIRTIO_KIND_BLOCK 2U

struct starstruck_virtio_region {
    uint32_t bar;
    uint32_t offset;
    uint32_t length;
};

struct starstruck_virtio_probe_result {
    uint32_t kind;
    uint32_t error;
    uint32_t has_device_config;
    uint32_t notify_offset_multiplier;
    struct starstruck_virtio_region common;
    struct starstruck_virtio_region notify;
    struct starstruck_virtio_region isr;
    struct starstruck_virtio_region device;
};

_Static_assert(sizeof(struct starstruck_virtio_region) == 12, "virtio region ABI");
_Static_assert(sizeof(struct starstruck_virtio_probe_result) == 64, "virtio probe ABI");

typedef int (*starstruck_virtio_config_read)(void *context, uint8_t offset, uint32_t *value);

/* Reads configuration space only through `read`; never writes it. */
uint32_t starstruck_rust_virtio_pci_probe(
    uint16_t vendor_id,
    uint16_t device_id,
    starstruck_virtio_config_read read,
    void *context,
    struct starstruck_virtio_probe_result *output);

/*
 * virtio-blk sector reads and scratch writes. Implemented in
 * rust/kernel/src/virtio/ffi.rs. The caller maps the register windows
 * (uncached) and two DMA pages; Rust negotiates, programs one queue, does
 * the request(s) and resets the device.
 */

#define STARSTRUCK_VIRTIO_BLK_READ_OK 0U
#define STARSTRUCK_VIRTIO_BLK_READ_BAD_ARGUMENT 1U
#define STARSTRUCK_VIRTIO_BLK_READ_INIT_FAILED 2U
#define STARSTRUCK_VIRTIO_BLK_READ_REQUEST_FAILED 3U
/* Reset did not complete: DMA may be live, so never release the DMA pages. */
#define STARSTRUCK_VIRTIO_BLK_READ_RESET_FAILED 4U
/* Scratch write check: sector 0 lacks the writable signature; nothing written. */
#define STARSTRUCK_VIRTIO_BLK_NOT_SCRATCH 5U
/* Scratch write check: the sector read back differs from what was written. */
#define STARSTRUCK_VIRTIO_BLK_VERIFY_MISMATCH 6U
/* Partition scan: no acceptable partition table; detail says why. */
#define STARSTRUCK_VIRTIO_BLK_PARTITION_INVALID 7U
/* FAT read: a FAT volume is damaged or unsupported; detail says why. */
#define STARSTRUCK_VIRTIO_BLK_FS_INVALID 8U
/* FAT read: no FAT volume (detail 0), or no file at the path (detail set). */
#define STARSTRUCK_VIRTIO_BLK_FS_NOT_FOUND 9U

#define STARSTRUCK_PARTITION_KIND_MBR 1U
#define STARSTRUCK_PARTITION_KIND_GPT 2U
#define STARSTRUCK_PARTITION_PREFIX_LEN 32U

/* Backup GPT state; an MBR disk has no backup and reports NOT_CHECKED. */
#define STARSTRUCK_GPT_BACKUP_NOT_CHECKED 0U
#define STARSTRUCK_GPT_BACKUP_VERIFIED 1U
#define STARSTRUCK_GPT_BACKUP_PROBLEM 2U

struct starstruck_virtio_blk_partition_scan {
    uint32_t kind;
    uint32_t count;
    uint64_t first_lba;
    uint64_t block_count;
    uint8_t first_block_prefix[STARSTRUCK_PARTITION_PREFIX_LEN];
    uint32_t gpt_backup;
    uint32_t gpt_backup_detail;
};

_Static_assert(sizeof(struct starstruck_virtio_blk_partition_scan) == 64,
    "virtio-blk partition scan ABI");

#define STARSTRUCK_FAT_READ_MAX_PATH 256U
#define STARSTRUCK_FAT_READ_PREFIX_LEN 64U

struct starstruck_virtio_blk_fat_read {
    uint32_t partition_index; /* 0-based slot in the partition table */
    uint32_t fat_type;        /* 12, 16 or 32 */
    uint64_t file_size;
    uint32_t bytes_read;      /* bytes of `data` filled */
    uint32_t reserved;
    uint8_t data[STARSTRUCK_FAT_READ_PREFIX_LEN];
};

_Static_assert(sizeof(struct starstruck_virtio_blk_fat_read) == 88,
    "virtio-blk FAT read ABI");

struct starstruck_virtio_blk_mmio {
    uint64_t common;
    uint64_t notify;
    uint64_t device;
    uint32_t common_length;
    uint32_t notify_length;
    uint32_t device_length;
    uint32_t notify_offset_multiplier;
};

struct starstruck_virtio_dma_page {
    uint64_t virt;
    uint64_t phys;
};

_Static_assert(sizeof(struct starstruck_virtio_blk_mmio) == 40, "virtio-blk mmio ABI");
_Static_assert(sizeof(struct starstruck_virtio_dma_page) == 16, "virtio dma page ABI");

/* Decodes a memory BAR (no sizing) and returns region physical base; 1 on success. */
uint32_t starstruck_rust_virtio_region_physical(
    uint32_t bar_low,
    uint32_t bar_high,
    uint32_t region_offset,
    uint32_t region_length,
    uint64_t *physical_out);

uint32_t starstruck_rust_virtio_blk_read_sector(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint64_t sector,
    uint8_t *sector_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/*
 * Writes a fixed test pattern to `sector` (never 0) and reads it back, then
 * does the same for the next two sectors through the Rust block-device
 * layer, but only if the device is writable and sector 0 starts with the
 * writable scratch signature. Returns a STARSTRUCK_VIRTIO_BLK_* code.
 */
uint32_t starstruck_rust_virtio_blk_scratch_write_check(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint64_t sector,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/*
 * Reads the disk's MBR or GPT partition table through the Rust block-device
 * layer, and block 0 of the first partition, then resets the device. Never
 * writes. Returns a STARSTRUCK_VIRTIO_BLK_* code.
 */
uint32_t starstruck_rust_virtio_blk_partition_scan(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    struct starstruck_virtio_blk_partition_scan *scan_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/*
 * Finds the first FAT12/16/32 partition and copies the start of the file at
 * `path` (`/`-separated, case-insensitive, at most
 * STARSTRUCK_FAT_READ_MAX_PATH bytes) into `result_out`, then resets the
 * device. Never writes. Returns a STARSTRUCK_VIRTIO_BLK_* code.
 */
uint32_t starstruck_rust_virtio_blk_fat_read(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    const uint8_t *path,
    size_t path_len,
    struct starstruck_virtio_blk_fat_read *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

#endif
