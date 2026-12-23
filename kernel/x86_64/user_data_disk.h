#ifndef STARSTRUCK_X86_64_USER_DATA_DISK_H
#define STARSTRUCK_X86_64_USER_DATA_DISK_H

#include <stddef.h>
#include <stdint.h>
#include "virtio_probe.h"

/*
 * The user data store on a virtio-blk disk (rust/kernel/src/virtio/
 * user_data_ffi.rs and storage/user_data.rs). A disk made for user data
 * starts sector 0 with STARSTRUCK_USER_DATA_SIGNATURE; both calls check it
 * and refuse any other disk. The saved state is one file on the disk's
 * first FAT16 or FAT32 volume, replaced whole on every save, so a crash
 * leaves the complete previous save or the complete new one.
 */

#define STARSTRUCK_USER_DATA_SIGNATURE "STARSTRUCK USER DATA DISK"

/* Status codes besides the STARSTRUCK_VIRTIO_BLK_* ones. */
#define STARSTRUCK_VIRTIO_BLK_NOT_USER_DATA 11U
#define STARSTRUCK_VIRTIO_BLK_USER_DATA_TOO_LARGE 12U
/* Detail with STARSTRUCK_VIRTIO_BLK_FS_WRITE_REFUSED: an earlier save was
 * cut off, so saving stays off until the disk is checked. */
#define STARSTRUCK_USER_DATA_DETAIL_NEEDS_CHECK 11U

struct starstruck_virtio_blk_user_data {
    uint32_t partition_index;
    /* 16 or 32. */
    uint32_t fat_bits;
    /* Read: 1 if something was saved. Write: 1 if this was the first save. */
    uint32_t found;
    uint32_t bytes;
};

_Static_assert(sizeof(struct starstruck_virtio_blk_user_data) == 16, "user data ABI");

struct starstruck_virtio_blk_user_data_recovery {
    uint32_t partition_index;
    uint32_t fat_bits;
    /* 1 if a cut-off save had left the volume dirty and it was repaired. */
    uint32_t repaired;
    uint32_t freed_clusters;
    uint32_t fat_sectors_fixed;
    uint32_t reserved;
};

_Static_assert(sizeof(struct starstruck_virtio_blk_user_data_recovery) == 24,
               "user data recovery ABI");

/*
 * After a save was cut off (crash or power cut), frees the clusters no file
 * or folder reaches, makes the FAT copies match and marks the volume clean,
 * so saving can carry on; the last complete save is untouched. Leaves a
 * volume that was not cut off alone. `scratch` holds one bit per cluster.
 */
uint32_t starstruck_rust_virtio_blk_user_data_recover(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint8_t *scratch,
    size_t scratch_len,
    struct starstruck_virtio_blk_user_data_recovery *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/*
 * Which file of the store a read or write is for. Both live in
 * /STARSTRUCK on the same volume; each save replaces only its own file.
 */
#define STARSTRUCK_USER_DATA_STORE_FILE 0U   /* USERDATA.BIN: Files, Settings */
#define STARSTRUCK_USER_DATA_STORE_WRAITH 1U /* WRAITH.BIN: WRAITH's lists, quarantine */

/* Reads the saved file `store` into `buffer`. Never writes. */
uint32_t starstruck_rust_virtio_blk_user_data_read(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint32_t store,
    uint8_t *buffer,
    size_t capacity,
    struct starstruck_virtio_blk_user_data *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

/* Saves `data` as the new contents of file `store` and reads it back. */
uint32_t starstruck_rust_virtio_blk_user_data_write(
    const struct starstruck_virtio_blk_mmio *mmio,
    const struct starstruck_virtio_dma_page *queue_page,
    const struct starstruck_virtio_dma_page *request_page,
    uint32_t store,
    const uint8_t *data,
    size_t data_len,
    struct starstruck_virtio_blk_user_data *result_out,
    uint64_t *capacity_out,
    uint32_t *detail_out);

#endif
