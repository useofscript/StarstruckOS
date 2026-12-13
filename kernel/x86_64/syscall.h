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
#define STARSTRUCK_X64_SYSCALL_MAX_WRITE 4096U

typedef int (*starstruck_x64_syscall_write_fn)(
    void *context, const char *bytes, size_t length);

struct starstruck_x64_syscall_context {
    struct starstruck_x64_scheduler *scheduler;
    starstruck_x64_syscall_write_fn write;
    void *write_context;
};

/*
 * Dispatch a normalized vector-0x80 frame. Returns zero without changing the
 * frame if the caller is not a validated user process; otherwise stores the
 * syscall result in RAX and returns one. EXIT never returns.
 *
 * ABI: RAX=number; RDI,RSI,RDX,R10,R8,R9=arguments.
 */
int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame);

/* Kernel-side bridge called by the assembly vector-0x80 entry stub. */
void starstruck_syscall_report(
    struct starstruck_x64_interrupt_frame *frame);

#endif
