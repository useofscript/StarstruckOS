#ifndef STARSTRUCK_BOOT_STATE_H
#define STARSTRUCK_BOOT_STATE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Persistent A/B boot-state record contract.
 *
 * The storage layer must write the inactive slot, flush it, then publish it
 * atomically according to the medium's guarantees. This module validates and
 * selects records; it does not perform device I/O.
 *
 * On-disk integer encoding is little-endian. The current supported targets
 * (x86-64 and legacy x86) are little-endian. Other architectures must decode
 * the record explicitly before calling these helpers.
 */

#define STARSTRUCK_BOOT_STATE_MAGIC 0x42535353u /* "SSSB" little-endian */
#define STARSTRUCK_BOOT_STATE_VERSION 1u
#define STARSTRUCK_BOOT_STATE_RECORD_SIZE 48u

enum starstruck_boot_state_status {
    STARSTRUCK_BOOT_STATE_EMPTY = 0,
    STARSTRUCK_BOOT_STATE_ATTEMPT_PENDING = 1,
    STARSTRUCK_BOOT_STATE_HEALTHY = 2,
    STARSTRUCK_BOOT_STATE_RECOVERY_PENDING = 3,
    STARSTRUCK_BOOT_STATE_REPAIR_COMMITTED = 4,
    STARSTRUCK_BOOT_STATE_REPAIR_ROLLED_BACK = 5
};

enum starstruck_boot_state_reason {
    STARSTRUCK_BOOT_STATE_REASON_NONE = 0,
    STARSTRUCK_BOOT_STATE_REASON_USER_REQUEST = 1,
    STARSTRUCK_BOOT_STATE_REASON_BOOT_TIMEOUT = 2,
    STARSTRUCK_BOOT_STATE_REASON_KERNEL_PANIC = 3,
    STARSTRUCK_BOOT_STATE_REASON_WATCHDOG = 4,
    STARSTRUCK_BOOT_STATE_REASON_IMAGE_INVALID = 5,
    STARSTRUCK_BOOT_STATE_REASON_UPDATE_FAILURE = 6
};

struct starstruck_boot_state_record {
    uint32_t magic;
    uint16_t version;
    uint16_t structure_size;
    uint64_t sequence;
    uint64_t boot_id;
    uint32_t status;
    uint32_t boot_attempt_count;
    uint32_t failure_reason;
    uint32_t flags;
    uint32_t reserved;
    uint32_t checksum;
};

/* Returns 1 only for a structurally valid record with a matching CRC-32. */
int starstruck_boot_state_validate(
    const struct starstruck_boot_state_record *record,
    size_t available_size);

/*
 * Returns 0 for slot A, 1 for slot B, or -1 if neither slot is valid.
 * Sequence comparison is wrap-safe when fewer than 2^63 writes separate
 * records. Equal or exactly half-range-ambiguous sequences prefer slot A.
 */
int starstruck_boot_state_select(
    const struct starstruck_boot_state_record *slot_a,
    size_t slot_a_size,
    const struct starstruck_boot_state_record *slot_b,
    size_t slot_b_size);

uint32_t starstruck_boot_state_crc32(const void *data, size_t size);

#endif
