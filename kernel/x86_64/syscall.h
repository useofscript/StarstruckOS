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
#define STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE 5U
#define STARSTRUCK_X64_SYSCALL_CHANNEL_SEND 6U
#define STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE 7U
#define STARSTRUCK_X64_SYSCALL_SPAWN 8U
#define STARSTRUCK_X64_SYSCALL_PROCESS_WAIT 9U
#define STARSTRUCK_X64_SYSCALL_PROCESS_KILL 10U
/* WRAITH only: pause (1), resume (2) or end (3) a program by process id. */
#define STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL 11U
#define STARSTRUCK_X64_PROCESS_CONTROL_SUSPEND 1U
#define STARSTRUCK_X64_PROCESS_CONTROL_RESUME 2U
#define STARSTRUCK_X64_PROCESS_CONTROL_END 3U
/* Add page_count zeroed RW/NX pages; returns the first one's address. */
#define STARSTRUCK_X64_SYSCALL_MEMORY_GROW 12U
#define STARSTRUCK_X64_SYSCALL_SLEEP 13U
#define STARSTRUCK_X64_SYSCALL_MAX_WRITE 4096U

/* Kernel object kinds held in handles, and the rights of a channel handle. */
#define STARSTRUCK_X64_OBJECT_KIND_CHANNEL 1U
#define STARSTRUCK_X64_CHANNEL_RIGHT_SEND 0x1U
#define STARSTRUCK_X64_CHANNEL_RIGHT_RECEIVE 0x2U
#define STARSTRUCK_X64_CHANNEL_RIGHTS \
    (STARSTRUCK_X64_CHANNEL_RIGHT_SEND | STARSTRUCK_X64_CHANNEL_RIGHT_RECEIVE)
/* A child program, as its parent sees it after spawn. */
#define STARSTRUCK_X64_OBJECT_KIND_PROCESS 2U
#define STARSTRUCK_X64_PROCESS_RIGHT_WAIT 0x1U
#define STARSTRUCK_X64_PROCESS_RIGHT_KILL 0x2U
#define STARSTRUCK_X64_PROCESS_RIGHTS \
    (STARSTRUCK_X64_PROCESS_RIGHT_WAIT | STARSTRUCK_X64_PROCESS_RIGHT_KILL)

struct starstruck_channel_pool;
struct starstruck_handle_table;
struct starstruck_x64_spawner;

/*
 * The kernel objects a handle can name, as one context for the kernel's
 * object callbacks: channels live in the pool, child programs in the
 * spawner. Either may be NULL; handles of that kind are then refused.
 */
/* One task asleep in channel receive on one endpoint; task_id 0 is free. */
struct starstruck_x64_channel_waiter {
    uint32_t endpoint;
    uint32_t reserved;
    uint64_t task_id;
};

/* Two endpoints per channel slot (STARSTRUCK_CHANNEL_SLOTS is 8). */
#define STARSTRUCK_X64_CHANNEL_WAITERS 16U

/*
 * The kernel's side of the Fyxa WRAITH service (docs/architecture/
 * wraith-hooks.md). WRAITH gets one end of a channel from the kernel, which
 * keeps the other: questions and notices go out on it, answers come back.
 * One question waits at a time; the asker sleeps until the answer, the
 * service's end closing, or `timeout_ticks`.
 */
struct starstruck_x64_wraith_monitor {
    /* The kernel's end of WRAITH's channel; 0 when none is registered. */
    uint32_t kernel_endpoint;
    uint32_t next_sequence;
    /* The question waiting for an answer (0: none) and its deadline. */
    uint32_t pending_sequence;
    uint32_t timeout_ticks;
    uint64_t pending_deadline;
    /* Questions asked, answered, and left without an answer. */
    uint32_t asked;
    uint32_t answered;
    uint32_t unanswered;
    /* Times the service's end was found closed. */
    uint32_t service_gone;
    /* A service has registered since boot (wraith-hooks.md, no-answer rules). */
    uint8_t armed;
    uint8_t reserved[7];
};

struct starstruck_x64_kernel_objects {
    struct starstruck_channel_pool *channels;
    struct starstruck_x64_spawner *spawner;
    /*
     * Wakes receivers when a message arrives or the other end closes; may
     * be NULL, and then nobody sleeps in channel receive.
     */
    struct starstruck_x64_scheduler *scheduler;
    /*
     * The 100 Hz timer count, for timed waits (WRAITH's answers). May be
     * NULL; then nothing waits for an answer.
     */
    const volatile uint64_t *ticks;
    struct starstruck_x64_channel_waiter
        channel_waiters[STARSTRUCK_X64_CHANNEL_WAITERS];
    struct starstruck_x64_wraith_monitor wraith;
};

/*
 * Register the WRAITH service: make its channel, keep one end and give the
 * other (one reference, for one handle with send and receive rights) in
 * *service_endpoint. The kernel calls this only for the program it starts
 * as WRAITH; programs have no call for it. From then on the monitor is
 * armed until the next boot. Returns 0, -16 (one is registered already) or
 * a channel error.
 */
int32_t starstruck_x64_wraith_register(
    struct starstruck_x64_kernel_objects *objects,
    uint32_t *service_endpoint_out);

/*
 * Start afresh, as at boot (disarmed, no channel). For the boot self-test,
 * which registers a stand-in service and must not leave the system armed.
 */
void starstruck_x64_wraith_reset(struct starstruck_x64_kernel_objects *objects);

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
    /*
     * The channel pool. The channel calls work only when it is set, the
     * object callbacks are set, and object_context is this same pool (so a
     * close drops the reference in the pool the handle came from);
     * otherwise they return -ENOSYS.
     */
    struct starstruck_channel_pool *channels;
    /* Starts programs for spawn; NULL makes spawn return -ENOSYS. */
    struct starstruck_x64_spawner *spawner;
};

/*
 * The kernel's object callbacks: context is a struct
 * starstruck_x64_kernel_objects. retain returns non-zero on success; unknown
 * kinds are refused. Use these as retain_object/release_object, and release
 * also as the process-teardown callback.
 */
int starstruck_x64_kernel_object_retain(
    void *context, uint32_t kind, uint32_t object);
void starstruck_x64_kernel_object_release(
    void *context, uint32_t kind, uint32_t object);

/*
 * Make a channel and put one end, with send and receive rights, into each
 * table: this is how the kernel connects two programs before they run. The
 * two tables may be the same. All or nothing: returns 0 and both handles,
 * or a negative errno (-EINVAL bad arguments, -ENFILE no free channel,
 * -EMFILE a table is full) with no handle and no channel left behind. Each
 * handle owns its end's reference, so close and teardown clean up.
 */
int32_t starstruck_x64_channel_connect(
    struct starstruck_channel_pool *pool,
    struct starstruck_handle_table *first_table,
    struct starstruck_handle_table *second_table,
    uint32_t *first_handle_out,
    uint32_t *second_handle_out);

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
 *
 * channel_create(pair_out): 0, after storing two u32 handles (one per end,
 * each with send and receive rights) at pair_out; or -EFAULT (pair_out not
 * 8 writable user bytes), -EMFILE (fewer than two free handle slots),
 * -ENFILE (no free channel) or -ENOMEM.
 * Both channel I/O calls return -EINVAL for a handle that is not a channel.
 * channel_send(handle, buffer, length): 0, or -EBADF, -EACCES (no send
 * right), -EMSGSIZE (length over 64), -EFAULT, -EAGAIN (the other end's
 * inbox is full) or -EPIPE (the other end is closed).
 * channel_receive(handle, buffer, capacity): the message length, or -EBADF,
 * -EACCES (no receive right), -EFAULT, -EAGAIN (empty, other end open),
 * -EPIPE (empty, other end closed) or -EMSGSIZE (capacity too small; the
 * message stays queued).
 */
int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame);

#endif
