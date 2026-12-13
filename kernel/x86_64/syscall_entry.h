#ifndef STARSTRUCK_X64_SYSCALL_ENTRY_H
#define STARSTRUCK_X64_SYSCALL_ENTRY_H

#include "syscall.h"

/*
 * Install the immutable dispatcher context used by the assembly entry stub.
 * The context and everything it references must outlive all syscall entries.
 * Configuration is one-shot; an existing context cannot be replaced.
 */
int starstruck_x64_syscall_entry_configure(
    struct starstruck_x64_syscall_context *context);

/* Called only by syscall_entry.S with a complete CPL3 interrupt frame. */
int starstruck_x64_syscall_entry_dispatch(
    struct starstruck_x64_interrupt_frame *frame);

#endif
