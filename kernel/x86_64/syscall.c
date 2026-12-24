#include "syscall.h"

#include "address_space.h"
#include "channel.h"
#include "handle_table.h"
#include "program_limits.h"
#include "program_spawn.h"
#include "syscall_args.h"
#include "user_fault.h"
#include "user_process.h"
#include "wraith_hooks.h"

#define STARSTRUCK_SYSCALL_EPERM 1LL
#define STARSTRUCK_SYSCALL_ESRCH 3LL
#define STARSTRUCK_SYSCALL_EIO 5LL
#define STARSTRUCK_SYSCALL_EBADF 9LL
#define STARSTRUCK_SYSCALL_ENOMEM 12LL
#define STARSTRUCK_SYSCALL_EACCES 13LL
#define STARSTRUCK_SYSCALL_EFAULT 14LL
#define STARSTRUCK_SYSCALL_EINVAL 22LL
#define STARSTRUCK_SYSCALL_EMFILE 24LL
#define STARSTRUCK_SYSCALL_ENOSYS 38LL
#define STARSTRUCK_SYSCALL_EMSGSIZE 90LL

_Static_assert(STARSTRUCK_X64_CHANNEL_RIGHTS <= 0xFFU,
    "channel rights must fit in a handle's 8-bit rights mask");

/*
 * Channel receivers asleep until a message reaches their endpoint or its
 * peer closes. Wakes may be spurious: a woken receiver checks again.
 */
static int channel_waiter_add(struct starstruck_x64_kernel_objects *objects,
    uint32_t endpoint, uint64_t task_id)
{
    struct starstruck_x64_channel_waiter *free_entry = NULL;
    uint32_t i;

    for (i = 0U; i < STARSTRUCK_X64_CHANNEL_WAITERS; ++i) {
        struct starstruck_x64_channel_waiter *entry = &objects->channel_waiters[i];
        if (entry->task_id != 0U && entry->endpoint == endpoint) {
            entry->task_id = task_id;
            return 1;
        }
        if (entry->task_id == 0U && free_entry == NULL)
            free_entry = entry;
    }
    if (free_entry == NULL)
        return 0;
    free_entry->endpoint = endpoint;
    free_entry->task_id = task_id;
    return 1;
}

static void channel_waiter_remove(struct starstruck_x64_kernel_objects *objects,
    uint32_t endpoint)
{
    uint32_t i;
    for (i = 0U; i < STARSTRUCK_X64_CHANNEL_WAITERS; ++i) {
        struct starstruck_x64_channel_waiter *entry = &objects->channel_waiters[i];
        if (entry->task_id != 0U && entry->endpoint == endpoint) {
            entry->task_id = 0U;
            entry->endpoint = 0U;
        }
    }
}

/* Forget every receive a task was asleep in (it was killed). */
static void channel_waiter_forget_task(
    struct starstruck_x64_kernel_objects *objects, uint64_t task_id)
{
    uint32_t i;
    for (i = 0U; i < STARSTRUCK_X64_CHANNEL_WAITERS; ++i) {
        struct starstruck_x64_channel_waiter *entry = &objects->channel_waiters[i];
        if (entry->task_id == task_id) {
            entry->task_id = 0U;
            entry->endpoint = 0U;
        }
    }
}

/* Wake the receiver asleep on `endpoint`, if there is one. */
static void channel_waiter_wake(struct starstruck_x64_kernel_objects *objects,
    uint32_t endpoint)
{
    uint32_t i;

    if (objects->scheduler == NULL || endpoint == 0U)
        return;
    for (i = 0U; i < STARSTRUCK_X64_CHANNEL_WAITERS; ++i) {
        struct starstruck_x64_channel_waiter *entry = &objects->channel_waiters[i];
        if (entry->task_id != 0U && entry->endpoint == endpoint) {
            uint64_t task_id = entry->task_id;
            entry->task_id = 0U;
            entry->endpoint = 0U;
            /* A task that is no longer asleep is simply not woken. */
            (void)starstruck_x64_scheduler_wake(objects->scheduler, task_id);
        }
    }
}

int32_t starstruck_x64_wraith_register(
    struct starstruck_x64_kernel_objects *objects,
    uint32_t *service_endpoint_out)
{
    uint32_t kernel_end = 0U, service_end = 0U;
    int32_t result;

    if (objects == NULL || objects->channels == NULL ||
        service_endpoint_out == NULL)
        return STARSTRUCK_CHANNEL_EINVAL;
    *service_endpoint_out = 0U;
    if (objects->wraith.kernel_endpoint != 0U)
        return -16;
    result = starstruck_rust_channel_create(
        objects->channels, &kernel_end, &service_end);
    if (result != STARSTRUCK_CHANNEL_OK)
        return result;
    objects->wraith.kernel_endpoint = kernel_end;
    objects->wraith.pending_sequence = 0U;
    if (objects->wraith.timeout_ticks == 0U)
        objects->wraith.timeout_ticks = STARSTRUCK_WRAITH_ANSWER_TIMEOUT_TICKS;
    objects->wraith.armed = 1U;
    *service_endpoint_out = service_end;
    return 0;
}

void starstruck_x64_wraith_reset(struct starstruck_x64_kernel_objects *objects)
{
    struct starstruck_x64_wraith_monitor *monitor;
    uint8_t *bytes;
    size_t i;

    if (objects == NULL)
        return;
    monitor = &objects->wraith;
    if (monitor->kernel_endpoint != 0U && objects->channels != NULL) {
        channel_waiter_remove(objects, monitor->kernel_endpoint);
        (void)starstruck_rust_channel_release(
            objects->channels, monitor->kernel_endpoint);
        channel_waiter_wake(objects,
            starstruck_rust_channel_peer(monitor->kernel_endpoint));
    }
    bytes = (uint8_t *)monitor;
    for (i = 0U; i < sizeof(*monitor); ++i)
        bytes[i] = 0U;
}

/*
 * Ask WRAITH about a program start and wait for the answer: at most
 * timeout_ticks, and less if the service's end closes. Returns
 * STARSTRUCK_WRAITH_ANSWER_ALLOW or _BLOCK, applying the no-answer rule
 * (wraith-hooks.md) when no answer comes. The caller is the asking program's
 * system call, so it may sleep.
 */
static uint8_t wraith_ask_launch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_kernel_objects *objects,
    uint8_t origin,
    uint64_t image_size)
{
    struct starstruck_x64_wraith_monitor *monitor = &objects->wraith;
    uint8_t message[STARSTRUCK_CHANNEL_MESSAGE_MAX];
    uint8_t answer = STARSTRUCK_WRAITH_ANSWER_NONE;
    uint64_t task_id, now, deadline;
    uint32_t sequence, received = 0U, answered_sequence = 0U;
    int32_t result;

    if (monitor->kernel_endpoint == 0U || objects->channels == NULL)
        return starstruck_rust_wraith_launch_without_answer(
            origin, monitor->armed);
    task_id = context->scheduler != NULL ?
        context->scheduler->current_task_id : 0U;
    now = objects->ticks != NULL ? *objects->ticks : 0U;
    deadline = now + monitor->timeout_ticks;

    /* One question at a time: wait a tick at a time for the one before. */
    while (monitor->pending_sequence != 0U && now < monitor->pending_deadline) {
        if (objects->ticks == NULL || objects->scheduler == NULL ||
            now >= deadline ||
            !starstruck_x64_scheduler_block_current_until(
                objects->scheduler, now, now + 1U))
            goto no_answer;
        now = *objects->ticks;
    }
    if (now >= deadline)
        goto no_answer;

    /* Answers that came too late for earlier questions are dropped. */
    while (starstruck_rust_channel_receive(objects->channels,
               monitor->kernel_endpoint, message, sizeof(message),
               &received) == STARSTRUCK_CHANNEL_OK)
        ;

    sequence = ++monitor->next_sequence;
    if (sequence == 0U)
        sequence = ++monitor->next_sequence;
    if (starstruck_rust_wraith_encode_launch(message, sequence, 0U,
            now * 10U, origin, (uint32_t)task_id, 0U, 0U, image_size) != 0)
        goto no_answer;
    ++monitor->asked;
    result = starstruck_rust_channel_send(objects->channels,
        monitor->kernel_endpoint, message, STARSTRUCK_WRAITH_EVENT_SIZE);
    if (result != STARSTRUCK_CHANNEL_OK) {
        /* EPIPE: the service is gone; EAGAIN: its inbox is full. */
        if (result == STARSTRUCK_CHANNEL_EPIPE)
            ++monitor->service_gone;
        goto unanswered;
    }
    channel_waiter_wake(objects,
        starstruck_rust_channel_peer(monitor->kernel_endpoint));
    monitor->pending_sequence = sequence;
    monitor->pending_deadline = deadline;

    for (;;) {
        int slept;

        result = starstruck_rust_channel_receive(objects->channels,
            monitor->kernel_endpoint, message, sizeof(message), &received);
        if (result == STARSTRUCK_CHANNEL_OK) {
            uint8_t decoded = starstruck_rust_wraith_decode_answer(
                message, received, &answered_sequence);
            if (decoded != STARSTRUCK_WRAITH_ANSWER_NONE &&
                answered_sequence == sequence) {
                answer = decoded;
                break;
            }
            continue;
        }
        if (result == STARSTRUCK_CHANNEL_EPIPE) {
            ++monitor->service_gone;
            break;
        }
        if (result != STARSTRUCK_CHANNEL_EAGAIN || objects->ticks == NULL ||
            objects->scheduler == NULL)
            break;
        now = *objects->ticks;
        if (now >= deadline ||
            !channel_waiter_add(objects, monitor->kernel_endpoint, task_id))
            break;
        /* Woken by the answer, the service's end closing, or the deadline. */
        slept = starstruck_x64_scheduler_block_current_until(
            objects->scheduler, now, deadline);
        channel_waiter_remove(objects, monitor->kernel_endpoint);
        if (slept == 0)
            break;
    }
    monitor->pending_sequence = 0U;
    if (answer != STARSTRUCK_WRAITH_ANSWER_NONE) {
        ++monitor->answered;
        return answer;
    }
unanswered:
    ++monitor->unanswered;
no_answer:
    return starstruck_rust_wraith_launch_without_answer(origin, monitor->armed);
}

int starstruck_x64_kernel_object_retain(
    void *context, uint32_t kind, uint32_t object)
{
    const struct starstruck_x64_kernel_objects *objects = context;

    if (objects == NULL)
        return 0;
    if (kind == STARSTRUCK_X64_OBJECT_KIND_CHANNEL && objects->channels != NULL)
        return starstruck_rust_channel_retain(objects->channels, object) ==
            STARSTRUCK_CHANNEL_OK;
    if (kind == STARSTRUCK_X64_OBJECT_KIND_PROCESS && objects->spawner != NULL)
        return starstruck_x64_spawn_object_retain(objects->spawner, object);
    return 0;
}

void starstruck_x64_kernel_object_release(
    void *context, uint32_t kind, uint32_t object)
{
    struct starstruck_x64_kernel_objects *objects = context;

    if (objects == NULL)
        return;
    if (kind == STARSTRUCK_X64_OBJECT_KIND_CHANNEL && objects->channels != NULL) {
        (void)starstruck_rust_channel_release(objects->channels, object);
        /* If that was the last reference, a receiver on the other end gets EPIPE. */
        channel_waiter_wake(objects, starstruck_rust_channel_peer(object));
    }
    else if (kind == STARSTRUCK_X64_OBJECT_KIND_PROCESS &&
             objects->spawner != NULL)
        starstruck_x64_spawn_object_release(objects->spawner, object);
}

static int syscall_current_process_valid(
    const struct starstruck_x64_syscall_context *context,
    const struct starstruck_x64_interrupt_frame *frame)
{
    const struct starstruck_x64_scheduler *scheduler;
    const struct starstruck_x64_scheduler_task *task;
    const struct starstruck_x64_user_process *process;

    if (context == NULL || context->scheduler == NULL || frame == NULL)
        return 0;

    scheduler = context->scheduler;
    task = scheduler->current;
    if (scheduler->initialized == 0U || task == NULL ||
        scheduler->current_task_id == 0U ||
        scheduler->current_task_id != task->id ||
        task->user_process == NULL || task->address_space == NULL ||
        !starstruck_x64_user_process_is_bound_to(
            task->user_process, scheduler, task->id) ||
        starstruck_x64_user_process_address_space(task->user_process) !=
            task->address_space ||
        !starstruck_x64_user_process_matches_snapshot(
            task->user_process, &task->user_process_snapshot) ||
        !starstruck_x64_user_process_validate(task->user_process) ||
        scheduler->cr3_switching_enabled == 0U ||
        scheduler->active_cr3 != task->address_space->vmm.root_physical_address ||
        !starstruck_address_space_validate(task->address_space) ||
        frame->vector != STARSTRUCK_X64_SYSCALL_VECTOR ||
        frame->error_code != 0U ||
        !starstruck_x64_user_fault_frame_valid(frame))
        return 0;

    process = task->user_process;
    if (!starstruck_address_space_user_range_accessible(
            starstruck_x64_user_process_address_space(process), frame->instruction_pointer, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        frame->stack_pointer == STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        !starstruck_address_space_user_range_accessible(
            starstruck_x64_user_process_address_space(process), frame->stack_pointer - 1U, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return 0;

    return 1;
}

int32_t starstruck_x64_channel_connect(
    struct starstruck_channel_pool *pool,
    struct starstruck_handle_table *first_table,
    struct starstruck_handle_table *second_table,
    uint32_t *first_handle_out,
    uint32_t *second_handle_out)
{
    uint32_t endpoints[2] = {0U, 0U};
    uint32_t handles[2] = {0U, 0U};
    uint32_t unused_kind = 0U;
    uint32_t unused_object = 0U;
    int32_t result;

    if (first_handle_out != NULL)
        *first_handle_out = 0U;
    if (second_handle_out != NULL)
        *second_handle_out = 0U;
    if (pool == NULL || first_table == NULL || second_table == NULL ||
        first_handle_out == NULL || second_handle_out == NULL)
        return -(int32_t)STARSTRUCK_SYSCALL_EINVAL;

    /* Each endpoint starts with one reference: the handle made for it. */
    result = starstruck_rust_channel_create(pool, &endpoints[0], &endpoints[1]);
    if (result != STARSTRUCK_CHANNEL_OK)
        return result;
    result = starstruck_rust_handle_insert(first_table,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHTS,
        endpoints[0], &handles[0]);
    if (result == STARSTRUCK_HANDLE_OK) {
        result = starstruck_rust_handle_insert(second_table,
            STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHTS,
            endpoints[1], &handles[1]);
        if (result != STARSTRUCK_HANDLE_OK)
            (void)starstruck_rust_handle_close(
                first_table, handles[0], &unused_kind, &unused_object);
    }
    if (result != STARSTRUCK_HANDLE_OK) {
        /* No handle survived, so drop both starting references. */
        (void)starstruck_rust_channel_release(pool, endpoints[0]);
        (void)starstruck_rust_channel_release(pool, endpoints[1]);
        return result;
    }
    *first_handle_out = handles[0];
    *second_handle_out = handles[1];
    return 0;
}

/*
 * The running program's limits: its spawn record's, or the defaults for a
 * program the kernel started (program_limits.h).
 */
static struct starstruck_program_limits syscall_current_limits(
    const struct starstruck_x64_syscall_context *context)
{
    struct starstruck_program_limits limits =
        starstruck_rust_program_limits_default();

    if (context->scheduler != NULL)
        (void)starstruck_x64_spawn_limits_of(context->spawner,
            context->scheduler->current_task_id, &limits);
    return limits;
}

static int64_t syscall_write(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t descriptor,
    uint64_t user_buffer,
    uint64_t length)
{
    uint8_t buffer[STARSTRUCK_X64_SYSCALL_MAX_WRITE];
    int64_t checked;

    /* Descriptor, length, sink and user-window checks live in Rust. */
    checked = starstruck_rust_syscall_write_check(
        descriptor, user_buffer, length, context->write != NULL ? 1U : 0U);
    if (checked <= 0)
        return checked;
    /* Never trust the boundary with the size of the bounce buffer. */
    if ((uint64_t)checked != length ||
        length > STARSTRUCK_X64_SYSCALL_MAX_WRITE)
        return -STARSTRUCK_SYSCALL_EINVAL;

    if (!starstruck_address_space_copy_from_user(
            starstruck_x64_user_process_address_space(process),
            buffer, user_buffer, (size_t)length))
        return -STARSTRUCK_SYSCALL_EFAULT;
    if (!context->write(context->write_context,
            (const char *)buffer, (size_t)length))
        return -STARSTRUCK_SYSCALL_EIO;

    return (int64_t)length;
}

static int syscall_object_ops_ready(
    const struct starstruck_x64_syscall_context *context)
{
    return context->retain_object != NULL && context->release_object != NULL;
}

static int64_t syscall_close(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t raw_handle)
{
    struct starstruck_handle_table *table;
    uint32_t kind = 0U;
    uint32_t object = 0U;
    int64_t handle;
    int32_t result;

    if (!syscall_object_ops_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    handle = starstruck_rust_syscall_handle_check(raw_handle);
    if (handle <= 0)
        return handle;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;

    result = starstruck_rust_handle_close(table, (uint32_t)handle, &kind, &object);
    if (result != STARSTRUCK_HANDLE_OK)
        return result;
    /* The handle is gone; now drop the reference it held. */
    context->release_object(context->object_context, kind, object);
    return 0;
}

static int64_t syscall_duplicate(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t raw_handle,
    uint64_t raw_rights)
{
    struct starstruck_handle_table *table;
    uint32_t kind = 0U;
    uint32_t source_rights = 0U;
    uint32_t object = 0U;
    uint32_t new_handle = 0U;
    int64_t handle;
    int64_t rights;
    int32_t live;
    int32_t result;

    if (!syscall_object_ops_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    handle = starstruck_rust_syscall_handle_check(raw_handle);
    if (handle <= 0)
        return handle;
    rights = starstruck_rust_syscall_rights_check(raw_rights);
    if (rights <= 0)
        return rights;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;

    result = starstruck_rust_handle_describe(
        table, (uint32_t)handle, &kind, &source_rights, &object);
    if (result != STARSTRUCK_HANDLE_OK)
        return result;
    /* Fail before taking a reference when the table would refuse anyway. */
    if (((uint32_t)rights & ~source_rights) != 0U)
        return STARSTRUCK_HANDLE_EACCES;
    live = starstruck_rust_handle_table_validate(table);
    if (live < 0)
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (live >= (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS)
        return STARSTRUCK_HANDLE_EMFILE;

    /* Take the new handle's reference first, so no handle ever lacks one. */
    if (!context->retain_object(context->object_context, kind, object))
        return -STARSTRUCK_SYSCALL_ENOMEM;
    result = starstruck_rust_handle_duplicate(
        table, (uint32_t)handle, (uint32_t)rights, &new_handle);
    if (result != STARSTRUCK_HANDLE_OK) {
        context->release_object(context->object_context, kind, object);
        return result;
    }
    return (int64_t)new_handle;
}

/*
 * The kernel's own object callbacks are set, with a context whose part for
 * this kind is the object store the call works on, so a later close drops
 * the reference in the store the handle came from.
 */
static struct starstruck_x64_kernel_objects *syscall_kernel_objects(
    const struct starstruck_x64_syscall_context *context)
{
    if (!syscall_object_ops_ready(context) ||
        context->retain_object != starstruck_x64_kernel_object_retain ||
        context->release_object != starstruck_x64_kernel_object_release)
        return NULL;
    return (struct starstruck_x64_kernel_objects *)context->object_context;
}

static int syscall_channels_ready(
    const struct starstruck_x64_syscall_context *context)
{
    const struct starstruck_x64_kernel_objects *objects =
        syscall_kernel_objects(context);
    return objects != NULL && context->channels != NULL &&
        objects->channels == context->channels;
}

static int syscall_processes_ready(
    const struct starstruck_x64_syscall_context *context)
{
    const struct starstruck_x64_kernel_objects *objects =
        syscall_kernel_objects(context);
    return objects != NULL && context->spawner != NULL &&
        objects->spawner == context->spawner;
}

static int64_t syscall_channel_create(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t pair_out)
{
    struct starstruck_address_space *space;
    struct starstruck_handle_table *table;
    uint32_t handles[2] = {0U, 0U};
    uint32_t kind = 0U;
    uint32_t object = 0U;
    int64_t checked;
    int32_t live;
    int32_t result;

    if (!syscall_channels_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    checked = starstruck_rust_syscall_channel_pair_check(pair_out);
    if (checked != 0)
        return checked;
    space = starstruck_x64_user_process_address_space(process);
    if (!starstruck_address_space_user_range_accessible(
            space, pair_out, sizeof(handles), STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return -STARSTRUCK_SYSCALL_EFAULT;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EMFILE;
    /* Fail before making a channel when both handles cannot fit. */
    live = starstruck_rust_handle_table_validate(table);
    if (live < 0)
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (live > (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS - 2)
        return -STARSTRUCK_SYSCALL_EMFILE;
    /* At most 4 whole channels per program: the pool has 8 for everyone. */
    live = starstruck_rust_handle_count_kind(table, STARSTRUCK_X64_OBJECT_KIND_CHANNEL);
    if (live < 0)
        return -STARSTRUCK_SYSCALL_EINVAL;
    checked = starstruck_rust_program_limit_new_channel(
        syscall_current_limits(context).channel_ends, (uint32_t)live);
    if (checked != 0)
        return checked;

    result = starstruck_x64_channel_connect(
        context->channels, table, table, &handles[0], &handles[1]);
    if (result != 0)
        return result;
    if (!starstruck_address_space_copy_to_user(
            space, pair_out, handles, sizeof(handles))) {
        /* Take both handles back and drop the references they held. */
        for (size_t i = 0U; i < 2U; ++i)
            if (starstruck_rust_handle_close(table, handles[i], &kind, &object) ==
                STARSTRUCK_HANDLE_OK)
                (void)starstruck_rust_channel_release(context->channels, object);
        return -STARSTRUCK_SYSCALL_EFAULT;
    }
    return 0;
}

static int64_t syscall_channel_send(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t raw_handle,
    uint64_t buffer,
    uint64_t length)
{
    uint8_t message[STARSTRUCK_CHANNEL_MESSAGE_MAX];
    struct starstruck_handle_table *table;
    uint32_t endpoint = 0U;
    int64_t handle;
    int32_t result;

    if (!syscall_channels_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    /* Handle, size and user-window checks live in Rust. */
    handle = starstruck_rust_syscall_channel_send_check(raw_handle, buffer, length);
    if (handle <= 0)
        return handle;
    /* Never trust the boundary with the size of the bounce buffer. */
    if (length > sizeof(message))
        return -STARSTRUCK_SYSCALL_EMSGSIZE;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;
    result = starstruck_rust_handle_lookup(table, (uint32_t)handle,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHT_SEND,
        &endpoint);
    if (result != STARSTRUCK_HANDLE_OK)
        return result;
    if (length != 0U &&
        !starstruck_address_space_copy_from_user(
            starstruck_x64_user_process_address_space(process),
            message, buffer, (size_t)length))
        return -STARSTRUCK_SYSCALL_EFAULT;
    result = starstruck_rust_channel_send(
        context->channels, endpoint, message, (size_t)length);
    if (result == STARSTRUCK_CHANNEL_OK)
        channel_waiter_wake(syscall_kernel_objects(context),
            starstruck_rust_channel_peer(endpoint));
    return result;
}

static int64_t syscall_channel_receive(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t raw_handle,
    uint64_t buffer,
    uint64_t capacity,
    uint64_t flags)
{
    uint8_t message[STARSTRUCK_CHANNEL_MESSAGE_MAX];
    struct starstruck_x64_kernel_objects *objects;
    struct starstruck_address_space *space;
    struct starstruck_handle_table *table;
    uint64_t window = 0U;
    uint32_t endpoint = 0U;
    uint32_t received = 0U;
    int64_t handle;
    int32_t result;

    if (!syscall_channels_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    /* Handle and user-window checks live in Rust; window is at most 64. */
    handle = starstruck_rust_syscall_channel_receive_check(
        raw_handle, buffer, capacity, &window);
    if (handle <= 0)
        return handle;
    if (window > sizeof(message))
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (starstruck_rust_syscall_channel_receive_flags_check(flags) != 0)
        return -STARSTRUCK_SYSCALL_EINVAL;
    space = starstruck_x64_user_process_address_space(process);
    /* Check the buffer before taking a message, so a bad buffer loses none. */
    if (window != 0U &&
        !starstruck_address_space_user_range_accessible(
            space, buffer, (size_t)window, STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return -STARSTRUCK_SYSCALL_EFAULT;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;
    objects = syscall_kernel_objects(context);
    for (;;) {
        /* Look the handle up again after each sleep. */
        result = starstruck_rust_handle_lookup(table, (uint32_t)handle,
            STARSTRUCK_X64_OBJECT_KIND_CHANNEL,
            STARSTRUCK_X64_CHANNEL_RIGHT_RECEIVE, &endpoint);
        if (result != STARSTRUCK_HANDLE_OK)
            return result;
        result = starstruck_rust_channel_receive(
            context->channels, endpoint, message, (size_t)window, &received);
        if (result != STARSTRUCK_CHANNEL_EAGAIN)
            break;
        /*
         * Nothing yet and the other end is open: sleep until a send or a
         * close on the other end wakes us. Nothing else runs between the
         * check and the sleep (kernel code is never paused), so a message
         * cannot be missed. If sleeping is not possible, return -EAGAIN.
         */
        if ((flags & STARSTRUCK_X64_CHANNEL_RECEIVE_NO_WAIT) != 0U ||
            objects->scheduler == NULL ||
            !channel_waiter_add(objects, endpoint,
                context->scheduler->current_task_id))
            return result;
        if (!starstruck_x64_scheduler_block_current(context->scheduler)) {
            channel_waiter_remove(objects, endpoint);
            return result;
        }
    }
    if (result != STARSTRUCK_CHANNEL_OK)
        return result;
    if ((uint64_t)received > window)
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (received != 0U &&
        !starstruck_address_space_copy_to_user(space, buffer, message, received))
        return -STARSTRUCK_SYSCALL_EFAULT;
    return (int64_t)received;
}

static int64_t syscall_spawn(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t image,
    uint64_t image_size,
    uint64_t handles,
    uint64_t handle_count,
    uint64_t user_limits)
{
    struct starstruck_program_limits parent_limits;
    struct starstruck_program_limits requested;
    struct starstruck_program_limits child_limits;
    struct starstruck_x64_kernel_objects *objects;
    struct starstruck_handle_table *table;
    uint64_t task_id = 0U;
    uint32_t object = 0U;
    uint32_t handle = 0U;
    int64_t checked;
    int32_t live;
    int32_t result;

    if (!syscall_processes_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    checked = starstruck_rust_syscall_spawn_check(
        image, image_size, handles, handle_count);
    if (checked != 0)
        return checked;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EMFILE;
    /* The new process handle needs a free slot once the passed ones leave. */
    live = starstruck_rust_handle_table_validate(table);
    if (live < 0)
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (handle_count == 0U && live >= (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS)
        return -STARSTRUCK_SYSCALL_EMFILE;
    /* At most 2 children per program: the system has 4 child records. */
    parent_limits = syscall_current_limits(context);
    if (context->scheduler != NULL) {
        checked = starstruck_rust_program_limit_new_child(
            parent_limits.children,
            starstruck_x64_spawn_children_of(context->spawner,
                context->scheduler->current_task_id));
        if (checked != 0)
            return checked;
    }
    /* Optional limits for the child (R8): never more than the parent has. */
    if (user_limits != 0U &&
        !starstruck_address_space_copy_from_user(
            starstruck_x64_user_process_address_space(process),
            &requested, user_limits, sizeof(requested)))
        return -STARSTRUCK_SYSCALL_EFAULT;
    checked = starstruck_rust_program_limits_for_child(&parent_limits,
        user_limits != 0U ? &requested : NULL, &child_limits);
    if (checked != 0)
        return checked;

    /*
     * Fyxa WRAITH checks every program start (wraith-hooks.md). Storage does
     * not record where a program file came from yet, so its origin is
     * unknown: it runs while no WRAITH service has registered since boot.
     */
    objects = syscall_kernel_objects(context);
    if (objects != NULL &&
        wraith_ask_launch(context, objects, STARSTRUCK_WRAITH_ORIGIN_UNKNOWN,
            image_size) == STARSTRUCK_WRAITH_ANSWER_BLOCK)
        return -STARSTRUCK_SYSCALL_EACCES;

    result = starstruck_x64_spawn_from_user(context->spawner,
        starstruck_x64_user_process_address_space(process), table,
        image, (size_t)image_size, handles, (size_t)handle_count, &task_id,
        &object);
    if (result != 0)
        return result;
    /* The child has not run yet: its limits hold from its first step. */
    (void)starstruck_x64_spawn_set_limits(context->spawner, task_id,
        &child_limits);
    if (context->scheduler != NULL)
        (void)starstruck_x64_scheduler_set_cpu_share(context->scheduler,
            task_id, child_limits.cpu_share);
    if (starstruck_rust_handle_insert(table, STARSTRUCK_X64_OBJECT_KIND_PROCESS,
            STARSTRUCK_X64_PROCESS_RIGHTS, object, &handle) != STARSTRUCK_HANDLE_OK) {
        /* Checked above, so not expected: the child runs on, unheld. */
        starstruck_x64_spawn_object_release(context->spawner, object);
        return -STARSTRUCK_SYSCALL_EMFILE;
    }
    return (int64_t)handle;
}

static int64_t syscall_process_wait(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t user_handle,
    uint64_t status_out)
{
    struct starstruck_address_space *space;
    struct starstruck_handle_table *table;
    uint64_t status = 0U;
    uint32_t object = 0U;
    int64_t checked;
    int32_t result;

    if (!syscall_processes_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    checked = starstruck_rust_syscall_process_wait_check(user_handle, status_out);
    if (checked < 0)
        return checked;
    space = starstruck_x64_user_process_address_space(process);
    /* Check the status buffer first so a bad one never loses the status. */
    if (!starstruck_address_space_user_range_accessible(
            space, status_out, sizeof(status), STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return -STARSTRUCK_SYSCALL_EFAULT;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;
    for (;;) {
        /* Look the handle up again after each sleep. */
        result = starstruck_rust_handle_lookup(table, (uint32_t)checked,
            STARSTRUCK_X64_OBJECT_KIND_PROCESS,
            STARSTRUCK_X64_PROCESS_RIGHT_WAIT, &object);
        if (result != STARSTRUCK_HANDLE_OK)
            return result;
        result = starstruck_x64_spawn_object_wait(
            context->spawner, object, &status);
        if (result != STARSTRUCK_X64_SPAWN_EAGAIN_WAIT)
            break;
        /*
         * The child still runs: sleep until the kernel reaps it. No other
         * task runs between the check above and the sleep (kernel code is
         * never paused), so its end cannot be missed. If sleeping is not
         * possible, report -EAGAIN as before.
         */
        if (!starstruck_x64_spawn_object_watch(context->spawner, object,
                context->scheduler->current_task_id) ||
            !starstruck_x64_scheduler_block_current(context->scheduler))
            return result;
    }
    if (result != 0)
        return result;
    if (!starstruck_address_space_copy_to_user(
            space, status_out, &status, sizeof(status)))
        return -STARSTRUCK_SYSCALL_EFAULT;
    return 0;
}

static int64_t syscall_process_kill(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t user_handle)
{
    struct starstruck_handle_table *table;
    uint64_t task_id = 0U;
    uint32_t object = 0U;
    int64_t checked;
    int32_t result;

    if (!syscall_processes_ready(context))
        return -STARSTRUCK_SYSCALL_ENOSYS;
    checked = starstruck_rust_syscall_process_kill_check(user_handle);
    if (checked < 0)
        return checked;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;
    result = starstruck_rust_handle_lookup(table, (uint32_t)checked,
        STARSTRUCK_X64_OBJECT_KIND_PROCESS, STARSTRUCK_X64_PROCESS_RIGHT_KILL,
        &object);
    if (result != STARSTRUCK_HANDLE_OK)
        return result;
    result = starstruck_x64_spawn_object_kill(context->spawner, object, &task_id);
    if (result != 0)
        return result;
    /* A child asleep in a receive will never wake: drop it from the table. */
    if (task_id != 0U)
        channel_waiter_forget_task(syscall_kernel_objects(context), task_id);
    return 0;
}

/*
 * memory_grow (system call 12): add zeroed, writable, not-executable pages
 * to the caller's memory, up to its limit (program_limits.h). Returns the
 * first new page's address. Pages stay until the program ends.
 */
static int64_t syscall_memory_grow(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t page_count)
{
    struct starstruck_x64_kernel_root_section root;
    struct starstruck_address_space *space;
    uint64_t address;
    int64_t checked;

    space = starstruck_x64_user_process_address_space(process);
    if (space == NULL || context->scheduler == NULL)
        return -STARSTRUCK_SYSCALL_ENOSYS;
    checked = starstruck_rust_program_limit_memory_grow(
        syscall_current_limits(context).heap_pages,
        starstruck_address_space_heap_pages(space), page_count);
    if (checked != 0)
        return checked;
    /* Page tables and new pages are written through the kernel's root. */
    if (!starstruck_x64_scheduler_enter_kernel_root(context->scheduler, &root))
        return -STARSTRUCK_SYSCALL_ENOMEM;
    address = starstruck_address_space_grow_heap(space, (uint32_t)page_count);
    starstruck_x64_scheduler_leave_kernel_root(context->scheduler, &root);
    if (address == 0U)
        return -STARSTRUCK_SYSCALL_ENOMEM;
    return (int64_t)address;
}

/*
 * sleep (system call 13): the caller waits, without using the processor,
 * until the timer count passes its deadline. A wake for any other reason
 * puts it back to sleep. Returns 0, -EINVAL (over a minute), or -ENOSYS
 * where there is no timer count or scheduler.
 */
static int64_t syscall_sleep(
    struct starstruck_x64_syscall_context *context,
    uint64_t milliseconds)
{
    struct starstruck_x64_kernel_objects *objects;
    uint64_t now, deadline;
    int64_t ticks;
    int slept;

    ticks = starstruck_rust_syscall_sleep_ticks(milliseconds);
    if (ticks < 0)
        return ticks;
    objects = syscall_kernel_objects(context);
    if (objects == NULL || objects->ticks == NULL || context->scheduler == NULL)
        return -STARSTRUCK_SYSCALL_ENOSYS;
    if (ticks == 0)
        return 0;
    now = *objects->ticks;
    deadline = now + (uint64_t)ticks;
    while (now < deadline) {
        slept = starstruck_x64_scheduler_block_current_until(
            context->scheduler, now, deadline);
        if (slept == 0)
            return -STARSTRUCK_SYSCALL_ENOSYS;
        if (slept == STARSTRUCK_X64_SLEEP_DEADLINE)
            break;
        now = *objects->ticks;
    }
    return 0;
}

/*
 * process_control (system call 11): Fyxa WRAITH pauses, resumes or ends a
 * program by its process id. Only a handle to the service's end of the
 * kernel's WRAITH channel counts; only programs started with spawn can be
 * named, never WRAITH itself.
 */
static int64_t syscall_process_control(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_user_process *process,
    uint64_t raw_handle,
    uint64_t pid,
    uint64_t action)
{
    struct starstruck_x64_kernel_objects *objects;
    struct starstruck_handle_table *table;
    uint32_t endpoint = 0U;
    int64_t handle;
    int32_t result;
    int done;

    objects = syscall_kernel_objects(context);
    if (objects == NULL || objects->channels == NULL ||
        objects->scheduler == NULL || context->spawner == NULL)
        return -STARSTRUCK_SYSCALL_ENOSYS;
    handle = starstruck_rust_syscall_process_control_check(raw_handle, pid, action);
    if (handle <= 0)
        return handle;
    table = starstruck_x64_user_process_handles(process);
    if (table == NULL)
        return -STARSTRUCK_SYSCALL_EBADF;
    result = starstruck_rust_handle_lookup(table, (uint32_t)handle,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHT_RECEIVE,
        &endpoint);
    if (result != STARSTRUCK_HANDLE_OK)
        return result;
    if (objects->wraith.kernel_endpoint == 0U ||
        endpoint != starstruck_rust_channel_peer(objects->wraith.kernel_endpoint))
        return -STARSTRUCK_SYSCALL_EACCES;
    if (pid == context->scheduler->current_task_id)
        return -STARSTRUCK_SYSCALL_EINVAL;
    if (!starstruck_x64_spawn_has_live_task(context->spawner, pid))
        return -STARSTRUCK_SYSCALL_ESRCH;
    if (action == STARSTRUCK_X64_PROCESS_CONTROL_SUSPEND)
        done = starstruck_x64_scheduler_suspend_user_process(objects->scheduler, pid);
    else if (action == STARSTRUCK_X64_PROCESS_CONTROL_RESUME)
        done = starstruck_x64_scheduler_resume_user_process(objects->scheduler, pid);
    else {
        done = starstruck_x64_scheduler_kill_user_process(objects->scheduler,
            pid, STARSTRUCK_X64_SPAWN_KILLED_STATUS);
        if (done)
            channel_waiter_forget_task(objects, pid);
    }
    return done ? 0 : -STARSTRUCK_SYSCALL_ESRCH;
}

int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame)
{
    struct starstruck_x64_scheduler *scheduler;
    struct starstruck_x64_user_process *process;
    int64_t result;

    if (!syscall_current_process_valid(context, frame))
        return 0;

    scheduler = context->scheduler;
    process = scheduler->current->user_process;

    switch (starstruck_rust_syscall_decode(frame->rax)) {
    case STARSTRUCK_X64_SYSCALL_KIND_EXIT:
        starstruck_x64_scheduler_exit_user_process(scheduler, frame->rdi);
    case STARSTRUCK_X64_SYSCALL_KIND_WRITE:
        result = syscall_write(context, process,
            frame->rdi, frame->rsi, frame->rdx);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_YIELD:
        result = starstruck_x64_scheduler_yield_current(scheduler)
            ? 0 : -STARSTRUCK_SYSCALL_EINVAL;
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_CLOSE:
        result = syscall_close(context, process, frame->rdi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_DUPLICATE:
        result = syscall_duplicate(context, process, frame->rdi, frame->rsi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_CREATE:
        result = syscall_channel_create(context, process, frame->rdi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_SEND:
        result = syscall_channel_send(context, process,
            frame->rdi, frame->rsi, frame->rdx);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_RECEIVE:
        result = syscall_channel_receive(context, process,
            frame->rdi, frame->rsi, frame->rdx, frame->r10);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_SPAWN:
        result = syscall_spawn(context, process,
            frame->rdi, frame->rsi, frame->rdx, frame->r10, frame->r8);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_PROCESS_WAIT:
        result = syscall_process_wait(context, process, frame->rdi, frame->rsi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_PROCESS_KILL:
        result = syscall_process_kill(context, process, frame->rdi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_MEMORY_GROW:
        result = syscall_memory_grow(context, process, frame->rdi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_SLEEP:
        result = syscall_sleep(context, frame->rdi);
        break;
    case STARSTRUCK_X64_SYSCALL_KIND_PROCESS_CONTROL:
        result = syscall_process_control(context, process, frame->rdi,
            frame->rsi, frame->rdx);
        break;
    default:
        result = -STARSTRUCK_SYSCALL_ENOSYS;
        break;
    }

    frame->rax = (uint64_t)result;
    return 1;
}
