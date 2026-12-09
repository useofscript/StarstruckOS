#ifndef STARSTRUCK_CRASH_RECORD_H
#define STARSTRUCK_CRASH_RECORD_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_CRASH_RECORD_MAGIC 0x43525353u
#define STARSTRUCK_CRASH_RECORD_VERSION 1u
#define STARSTRUCK_CRASH_MESSAGE_CAPACITY 128u
#define STARSTRUCK_CRASH_RECORD_SIZE 208u

enum starstruck_crash_reason {
    STARSTRUCK_CRASH_REASON_KERNEL_PANIC = 1,
    STARSTRUCK_CRASH_REASON_CPU_EXCEPTION = 2,
    STARSTRUCK_CRASH_REASON_WATCHDOG = 3,
    STARSTRUCK_CRASH_REASON_ASSERTION = 4
};

#define STARSTRUCK_CRASH_FLAG_DOUBLE_FAULT (1u << 0)
#define STARSTRUCK_CRASH_FLAG_NESTED_PANIC  (1u << 1)
#define STARSTRUCK_CRASH_FLAG_WATCHDOG      (1u << 2)
#define STARSTRUCK_CRASH_KNOWN_FLAGS \
    (STARSTRUCK_CRASH_FLAG_DOUBLE_FAULT | \
     STARSTRUCK_CRASH_FLAG_NESTED_PANIC | \
     STARSTRUCK_CRASH_FLAG_WATCHDOG)

/*
 * Compact, pointer-free crash handoff record. The panic path fills this
 * structure in reserved memory using bounded operations only. It must not
 * allocate, acquire general-purpose locks, or write to the filesystem.
 *
 * The record uses the platform's little-endian representation. The next boot
 * validates the complete record before consuming any field.
 */
struct starstruck_crash_record {
    uint32_t magic;
    uint16_t version;
    uint16_t structure_size;
    uint64_t boot_id;
    uint32_t reason;
    uint32_t cpu_id;
    uint64_t instruction_pointer;
    uint64_t stack_pointer;
    uint64_t frame_pointer;
    uint64_t exception_error_code;
    uint64_t flags;
    uint32_t message_size;
    uint32_t reserved;
    char message[STARSTRUCK_CRASH_MESSAGE_CAPACITY];
    uint32_t checksum;
    uint32_t reserved_tail;
};

/* Returns 1 only when size, version, fields, and CRC-32 are valid. */
int starstruck_crash_record_validate(
    const struct starstruck_crash_record *record,
    size_t available_size);

#endif
