#ifndef STARSTRUCK_X64_SYSCALL_ENTRY_H
#define STARSTRUCK_X64_SYSCALL_ENTRY_H

#include "syscall.h"

/*
 * Copy the dispatcher context's pointer values into private one-time storage.
 * The caller's context object may then go out of scope or be modified. The
 * scheduler, write callback, and write_context target must still outlive every
 * syscall entry. Configure before enabling the DPL3 gate; configuration is
 * one-shot and cannot be replaced.
 */
int starstruck_x64_syscall_entry_configure(
    struct starstruck_x64_syscall_context *context);

/*
 * Replace the kernel-object callbacks used by close and duplicate, after
 * configure. Pass both callbacks, or both NULL with a NULL context to turn
 * the two calls off (they then return -ENOSYS). Call only while no system
 * call can be running.
 */
int starstruck_x64_syscall_entry_set_object_ops(
    starstruck_x64_syscall_retain_fn retain,
    starstruck_x64_syscall_release_fn release,
    void *object_context);

/* Called only by syscall_entry.S with a complete CPL3 interrupt frame. */
int starstruck_x64_syscall_entry_dispatch(
    struct starstruck_x64_interrupt_frame *frame);

#endif
