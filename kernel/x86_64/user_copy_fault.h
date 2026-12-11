#ifndef STARSTRUCK_X64_USER_COPY_FAULT_H
#define STARSTRUCK_X64_USER_COPY_FAULT_H

#include <stddef.h>
#include <stdint.h>

#include "interrupt_frame.h"

int starstruck_x64_user_copy_begin(uint64_t user_address, size_t length);
int starstruck_x64_user_copy_end(void);
int starstruck_x64_user_copy_handle_page_fault(
    struct starstruck_x64_interrupt_frame *frame,
    uint64_t fault_address);

/* Returns 1 on completion and 0 when a user-range page fault was fixed up. */
int starstruck_x64_copy_bytes(
    void *destination,
    const void *source,
    size_t length);

#endif
