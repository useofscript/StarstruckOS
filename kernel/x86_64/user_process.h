#ifndef STARSTRUCK_X86_64_USER_PROCESS_H
#define STARSTRUCK_X86_64_USER_PROCESS_H

#include <stdint.h>

#include "address_space.h"
#include "user_iret_frame.h"

/*
 * Kernel-owned launch metadata for a future ring-3 process.
 * This object does not schedule the process or execute IRETQ.
 * Callers must zero-initialize it before the first prepare operation.
 */
struct starstruck_x64_user_process {
    struct starstruck_address_space *address_space;
    struct starstruck_x64_user_iret_frame initial_frame;
    uint64_t entry;
    uint64_t stack_pointer;
    uint8_t initialized;
};

/*
 * Validate executable entry and writable stack mappings in one trusted
 * address space, retain that address space, and build a sanitized IRETQ frame.
 * The stack pointer is the initial top-of-stack and must be 16-byte aligned.
 */
int starstruck_x64_user_process_prepare(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_pointer,
    uint64_t requested_rflags);

/* Revalidate launch mappings and the immutable privilege-transition frame. */
int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process);

/* Release the retained address-space reference and clear the descriptor. */
int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process);

#endif
