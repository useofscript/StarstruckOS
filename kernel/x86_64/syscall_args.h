#ifndef STARSTRUCK_X64_SYSCALL_ARGS_H
#define STARSTRUCK_X64_SYSCALL_ARGS_H

#include <stdint.h>

/*
 * Pure syscall-number decoding and argument validation, implemented in
 * no_std Rust (rust/kernel/src/syscall_args.rs).
 *
 * These calls never read user memory or kernel state. A write range accepted
 * here is only numerically inside the user window; the dispatcher must still
 * copy through the bounded address-space helper.
 */

#define STARSTRUCK_X64_SYSCALL_KIND_EXIT 0U
#define STARSTRUCK_X64_SYSCALL_KIND_WRITE 1U
#define STARSTRUCK_X64_SYSCALL_KIND_YIELD 2U
#define STARSTRUCK_X64_SYSCALL_KIND_CLOSE 3U
#define STARSTRUCK_X64_SYSCALL_KIND_DUPLICATE 4U
#define STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_CREATE 5U
#define STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_SEND 6U
#define STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_RECEIVE 7U
#define STARSTRUCK_X64_SYSCALL_KIND_SPAWN 8U
#define STARSTRUCK_X64_SYSCALL_KIND_PROCESS_WAIT 9U
#define STARSTRUCK_X64_SYSCALL_KIND_PROCESS_KILL 10U
#define STARSTRUCK_X64_SYSCALL_KIND_PROCESS_CONTROL 11U
#define STARSTRUCK_X64_SYSCALL_KIND_MEMORY_GROW 12U
#define STARSTRUCK_X64_SYSCALL_KIND_SLEEP 13U
#define STARSTRUCK_X64_SYSCALL_KIND_UNKNOWN 0xFFFFFFFFU

/* Map a raw RAX value to one of the STARSTRUCK_X64_SYSCALL_KIND_* values. */
uint32_t starstruck_rust_syscall_decode(uint64_t number);

/*
 * Check write(descriptor, user_buffer, length) before any user memory is
 * read. Returns a negative errno to reject the call, 0 when there is nothing
 * to copy, or the number of bytes the caller may copy (1..4096).
 * sink_present is non-zero when an output sink exists.
 */
int64_t starstruck_rust_syscall_write_check(
    uint64_t descriptor,
    uint64_t user_buffer,
    uint64_t length,
    uint32_t sink_present);

/* A handle argument: the handle (1..UINT32_MAX) or -EBADF. */
int64_t starstruck_rust_syscall_handle_check(uint64_t raw);

/* A rights argument: the mask (1..255) or -EINVAL. */
int64_t starstruck_rust_syscall_rights_check(uint64_t raw);

/* channel_create's output: 0, or -EFAULT unless 8 bytes fit in user space. */
int64_t starstruck_rust_syscall_channel_pair_check(uint64_t pair_out);

/*
 * channel_send(handle, buffer, length): the handle, or -EBADF, -EMSGSIZE
 * (length over 64) or -EFAULT, checked in that order.
 */
int64_t starstruck_rust_syscall_channel_send_check(
    uint64_t handle, uint64_t buffer, uint64_t length);

/*
 * channel_receive(handle, buffer, capacity): the handle, with the bytes that
 * may be written (capacity capped at 64) in window_out; or -EBADF, -EFAULT
 * or -EINVAL (window_out NULL), with window_out set to 0.
 */
int64_t starstruck_rust_syscall_channel_receive_check(
    uint64_t handle, uint64_t buffer, uint64_t capacity, uint64_t *window_out);

/* channel_receive's flags (R10): 0 sleeps while the inbox is empty, NO_WAIT
 * returns -EAGAIN at once; any other bit is -EINVAL. */
#define STARSTRUCK_X64_CHANNEL_RECEIVE_NO_WAIT 1ULL
int64_t starstruck_rust_syscall_channel_receive_flags_check(uint64_t flags);

/*
 * spawn(image, image_size, handles, handle_count): 0, or -EINVAL (size 0 or
 * more than 8 handles), -E2BIG (image over 64 KiB) or -EFAULT (a range
 * outside the user window). Only numbers are checked; no memory is read.
 */
int64_t starstruck_rust_syscall_spawn_check(
    uint64_t image, uint64_t image_size, uint64_t handles, uint64_t handle_count);

/* process_kill(handle): the handle, or -EBADF. */
int64_t starstruck_rust_syscall_process_kill_check(uint64_t handle);

/* process_wait(handle, status_out): the handle, or -EBADF or -EFAULT. */
int64_t starstruck_rust_syscall_process_wait_check(
    uint64_t handle, uint64_t status_out);

/* process_control(handle, pid, action): the handle, or -EBADF / -EINVAL. */
/* Timer ticks for sleep(milliseconds), rounded up, or -22 (over a minute). */
int64_t starstruck_rust_syscall_sleep_ticks(uint64_t milliseconds);

int64_t starstruck_rust_syscall_process_control_check(
    uint64_t handle, uint64_t pid, uint64_t action);

#endif
