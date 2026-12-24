#ifndef STARSTRUCK_X64_PROGRAM_LIMITS_H
#define STARSTRUCK_X64_PROGRAM_LIMITS_H

#include <stdint.h>

/*
 * Per-program limits on the kernel's shared pools, implemented in Rust
 * (rust/kernel/src/program_limits.rs). See docs/architecture/
 * program-limits.md.
 */

/* Defaults. Channel ends one program may hold when it creates a channel (4 channels). */
#define STARSTRUCK_PROGRAM_MAX_CHANNEL_ENDS 8U
/* Children one program may have running or not yet cleaned up. */
#define STARSTRUCK_PROGRAM_MAX_CHILDREN 2U
/* Extra memory pages one program may ask for with memory_grow (256 KiB). */
#define STARSTRUCK_PROGRAM_MAX_HEAP_PAGES 64U

/*
 * One program's limits (rust ProgramLimits). cpu_share is timer ticks per
 * 100-tick window, 0 for no processor-time budget. A program passes one to
 * spawn (in R8) to give its child smaller limits; see service-manager.md.
 */
struct starstruck_program_limits {
    uint32_t heap_pages;
    uint32_t children;
    uint32_t channel_ends;
    uint32_t cpu_share;
};

_Static_assert(sizeof(struct starstruck_program_limits) == 16U,
    "matches rust ProgramLimits");

/* The limits a program gets when nothing else is said. */
struct starstruck_program_limits starstruck_rust_program_limits_default(void);

/*
 * The child's limits from its parent's and an optional request (NULL for
 * none: the defaults, lowered to the parent's). 0, -1 (EPERM: more than the
 * parent has) or -22 (EINVAL: more than the kernel supports).
 */
int64_t starstruck_rust_program_limits_for_child(
    const struct starstruck_program_limits *parent,
    const struct starstruck_program_limits *requested,
    struct starstruck_program_limits *out);

/* 0, or -24 (EMFILE) when one more channel would pass `limit` ends. */
int64_t starstruck_rust_program_limit_new_channel(
    uint32_t limit, uint32_t ends_held);
/* 0, or -11 (EAGAIN) when one more child would pass `limit`. */
int64_t starstruck_rust_program_limit_new_child(
    uint32_t limit, uint32_t live_children);

/* 0, -22 (EINVAL: 0 pages) or -12 (ENOMEM: past `limit` pages). */
int64_t starstruck_rust_program_limit_memory_grow(
    uint32_t limit, uint32_t held, uint64_t count);

#endif
