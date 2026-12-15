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
#define STARSTRUCK_VIRTIO_KIND_GPU 16U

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
/* File read: a volume of the requested format is damaged; detail says why. */
#define STARSTRUCK_VIRTIO_BLK_FS_INVALID 8U
/* File read: no such volume (detail 0), or no file at the path (detail set). */
#define STARSTRUCK_VIRTIO_BLK_FS_NOT_FOUND 9U
/* File write only: the volume refused the write (full, needs a check, not 8.3). */
#define STARSTRUCK_VIRTIO_BLK_FS_WRITE_REFUSED 10U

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

/* File read: which format to look for. */
#define STARSTRUCK_FS_KIND_FAT 1U
#define STARSTRUCK_FS_KIND_EXT2 2U
#define STARSTRUCK_FS_KIND_EXFAT 3U
#define STARSTRUCK_FS_KIND_NTFS 4U
/* File read result `format` for ext2, exFAT and NTFS; FAT reports 12, 16 or 32. */
#define STARSTRUCK_FORMAT_EXT2 2U
#define STARSTRUCK_FORMAT_EXFAT 3U
#define STARSTRUCK_FORMAT_NTFS 4U

#define STARSTRUCK_FILE_READ_MAX_PATH 256U
#define STARSTRUCK_FILE_READ_PREFIX_LEN 64U

struct starstruck_virtio_blk_file_read {
    uint32_t partition_index; /* 0-based slot in the partition table */
    uint32_t format;          /* 12, 16 or 32 for FAT; STARSTRUCK_FORMAT_EXT2, _EXFAT or _NTFS */
    uint64_t file_size;
    uint32_t bytes_read;      /* bytes of `data` filled */
    uint32_t reserved;
    uint8_t data[STARSTRUCK_FILE_READ_PREFIX_LEN];
};

_Static_assert(sizeof(struct starstruck_virtio_blk_file_read) == 88,
    "virtio-blk file read ABI");

#define STARSTRUCK_FILE_WRITE_MAX_DATA 512U
#define STARSTRUCK_FILE_WRITE_CREATED 1U
#define STARSTRUCK_FILE_WRITE_REPLACED 2U

struct starstruck_virtio_blk_file_write {
    uint32_t partition_index; /* 0-based slot in the partition table */
    uint32_t format;          /* 16 or 32 */
    uint32_t action;          /* STARSTRUCK_FILE_WRITE_* */
    uint32_t bytes_written;   /* also read back through a fresh mount */
};

_Static_assert(sizeof(struct starstruck_virtio_blk_file_write) == 16,
    "virtio-blk file write ABI");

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
 * Finds the first partition holding a volume of `kind` (STARSTRUCK_FS_KIND_*:
 * FAT12/16/32, ext2, exFAT or NTFS) and copies the start of the file at `path`
 * (`/`-separated, at most STARSTRUCK_FILE_READ_MAX_PATH bytes; FAT ignores
 * ASCII case, exFAT and NTFS ignore case through the volume's up-case table, ext2
 * does not) into `result_out`, then resets the device.
 * Never writes. Returns a STARSTRUCK_VIRTIO_BLK_* code.
 */
uint32_t starstruck_rust_virtio_blk_file_read(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint32_t kind,
    const uint8_t *path,
    size_t path_len,
    struct starstruck_virtio_blk_file_read *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/*
 * Creates or replaces the file at `path` (8.3 names) with `data` (at most
 * STARSTRUCK_FILE_WRITE_MAX_DATA bytes) on the first FAT16 or FAT32 volume,
 * reads it back through a fresh mount, then resets the device. Writes only
 * if the device is writable, can flush, and sector 0 starts with the
 * writable scratch signature. Returns a STARSTRUCK_VIRTIO_BLK_* code.
 */
uint32_t starstruck_rust_virtio_blk_file_write(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    const uint8_t *path,
    size_t path_len,
    const uint8_t *data,
    size_t data_len,
    struct starstruck_virtio_blk_file_write *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/* virtio-gpu test picture: memory the CPU draws into and the device reads,
 * one physically contiguous, page-aligned run. */
struct starstruck_virtio_gpu_backing {
    uint64_t virt;
    uint64_t phys;
    uint64_t len;
};

struct starstruck_virtio_gpu_test_result {
    uint32_t width;
    uint32_t height;
    uint32_t flushes;
    uint32_t detail;
};

_Static_assert(sizeof(struct starstruck_virtio_gpu_backing) == 24, "virtio-gpu backing ABI");
_Static_assert(sizeof(struct starstruck_virtio_gpu_test_result) == 16,
               "virtio-gpu test result ABI");

#define STARSTRUCK_VIRTIO_GPU_TEST_OK 0U
#define STARSTRUCK_VIRTIO_GPU_TEST_BAD_ARGUMENT 1U
#define STARSTRUCK_VIRTIO_GPU_TEST_INIT_FAILED 2U
#define STARSTRUCK_VIRTIO_GPU_TEST_START_FAILED 3U
#define STARSTRUCK_VIRTIO_GPU_TEST_DRAW_FAILED 4U
/* The device did not finish its reset: keep every page handed over. */
#define STARSTRUCK_VIRTIO_GPU_TEST_RESET_FAILED 5U

/* Draw the test picture on scanout 0 and reset the device. Rust side:
 * rust/kernel/src/virtio/ffi.rs. */
uint32_t starstruck_rust_virtio_gpu_test_picture(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *command_page,
    const struct starstruck_virtio_gpu_backing *backing,
    struct starstruck_virtio_gpu_test_result *result_out);

/* The desktop's screen on virtio-gpu (rust/kernel/src/virtio/ffi.rs). Open
 * shows `backing` (width x height, BGRX, rows width * 4 bytes apart) and
 * keeps the device running; flush shows one changed rectangle; close resets
 * the device. Keep mappings, pages, backing and bus mastering in place until
 * close returns OK; on RESET_FAILED keep the memory out of use for good. */
#define STARSTRUCK_VIRTIO_GPU_SCREEN_OK 0U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_BAD_ARGUMENT 1U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_INIT_FAILED 2U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_START_FAILED 3U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_FLUSH_FAILED 4U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_RESET_FAILED 5U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_NOT_OPEN 6U
#define STARSTRUCK_VIRTIO_GPU_SCREEN_BUSY 7U

uint32_t starstruck_rust_virtio_gpu_screen_open(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *command_page,
    const struct starstruck_virtio_gpu_backing *backing,
    uint32_t width,
    uint32_t height,
    uint32_t *detail_out);
uint32_t starstruck_rust_virtio_gpu_screen_flush(
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t *detail_out);
uint32_t starstruck_rust_virtio_gpu_screen_close(uint32_t *detail_out);

#endif
