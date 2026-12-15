#ifndef STARSTRUCK_X64_SYSCALL_H
#define STARSTRUCK_X64_SYSCALL_H

#include <stddef.h>
#include <stdint.h>

#include "interrupt_frame.h"
#include "scheduler.h"

#define STARSTRUCK_X64_SYSCALL_VECTOR 0x80U
#define STARSTRUCK_X64_SYSCALL_EXIT 0U
#define STARSTRUCK_X64_SYSCALL_WRITE 1U
#define STARSTRUCK_X64_SYSCALL_YIELD 2U
#define STARSTRUCK_X64_SYSCALL_CLOSE 3U
#define STARSTRUCK_X64_SYSCALL_DUPLICATE 4U
#define STARSTRUCK_X64_SYSCALL_MAX_WRITE 4096U

typedef int (*starstruck_x64_syscall_write_fn)(
    void *context, const char *bytes, size_t length);

/*
 * Kernel-object references. Every open handle holds one reference on its
 * object: duplicate takes one with retain (non-zero on success) before the
 * new handle exists, and close drops one with release after the handle is
 * gone. release has the same shape as the process-teardown callback, so the
 * same function serves both.
 */
typedef int (*starstruck_x64_syscall_retain_fn)(
    void *context, uint32_t kind, uint32_t object);
typedef void (*starstruck_x64_syscall_release_fn)(
    void *context, uint32_t kind, uint32_t object);

struct starstruck_x64_syscall_context {
    struct starstruck_x64_scheduler *scheduler;
    starstruck_x64_syscall_write_fn write;
    void *write_context;
    /* Both NULL: close and duplicate return -ENOSYS. */
    starstruck_x64_syscall_retain_fn retain_object;
    starstruck_x64_syscall_release_fn release_object;
    void *object_context;
};

/*
 * Dispatch a normalized vector-0x80 frame. Returns zero without changing the
 * frame if the caller is not a validated user process; otherwise stores the
 * syscall result in RAX and returns one. EXIT never returns.
 *
 * ABI: RAX=number; RDI,RSI,RDX,R10,R8,R9=arguments.
 *
 * close(handle): 0, or -EBADF if the caller has no such open handle.
 * duplicate(handle, rights): the new handle (positive), or -EBADF (no such
 * handle), -EINVAL (rights not a non-zero 8-bit mask), -EACCES (rights the
 * source lacks), -EMFILE (table full) or -ENOMEM (object refused a new
 * reference).
 */
int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame);

#endif
