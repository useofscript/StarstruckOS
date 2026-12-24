#ifndef STARSTRUCK_X64_PROGRAM_LIMITS_H
#define STARSTRUCK_X64_PROGRAM_LIMITS_H

#include <stdint.h>

/*
 * Per-program limits on the kernel's shared pools, implemented in Rust
 * (rust/kernel/src/program_limits.rs). See docs/architecture/
 * program-limits.md.
 */

/* Channel ends one program may hold when it creates a channel (4 channels). */
#define STARSTRUCK_PROGRAM_MAX_CHANNEL_ENDS 8U
/* Children one program may have running or not yet cleaned up. */
#define STARSTRUCK_PROGRAM_MAX_CHILDREN 2U
/* Extra memory pages one program may ask for with memory_grow (256 KiB). */
#define STARSTRUCK_PROGRAM_MAX_HEAP_PAGES 64U

/* 0, or -24 (EMFILE) when one more channel would pass the limit. */
int64_t starstruck_rust_program_limit_new_channel(uint32_t ends_held);
/* 0, or -11 (EAGAIN) when one more child would pass the limit. */
int64_t starstruck_rust_program_limit_new_child(uint32_t live_children);

/* 0, -22 (EINVAL: 0 pages) or -12 (ENOMEM: past the limit). */
int64_t starstruck_rust_program_limit_memory_grow(uint32_t held, uint64_t count);

#endif
