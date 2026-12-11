#ifndef STARSTRUCK_X64_TSS_H
#define STARSTRUCK_X64_TSS_H

#include <stdint.h>

#define STARSTRUCK_TSS_IST_STACK_MIN_SIZE 4096ULL
#define STARSTRUCK_TSS_RSP0_STACK_MIN_SIZE 4096ULL
#define STARSTRUCK_X64_CANONICAL_LIMIT 0x0000800000000000ULL

struct starstruck_x64_tss {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

int starstruck_tss_configure_rsp0(
    struct starstruck_x64_tss *tss,
    uint64_t stack_base,
    uint64_t stack_size);

int starstruck_tss_configure_ist1(
    struct starstruck_x64_tss *tss,
    uint64_t stack_base,
    uint64_t stack_size);

int starstruck_tss_encode_descriptor(
    uint64_t tss_base,
    uint32_t tss_limit,
    uint64_t *descriptor_low,
    uint64_t *descriptor_high);

#endif
