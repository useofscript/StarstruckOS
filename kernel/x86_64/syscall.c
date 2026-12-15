#include "syscall.h"

#include "address_space.h"
#include "handle_table.h"
#include "syscall_args.h"
#include "user_fault.h"
#include "user_process.h"

#define STARSTRUCK_SYSCALL_EIO 5LL
#define STARSTRUCK_SYSCALL_EBADF 9LL
#define STARSTRUCK_SYSCALL_ENOMEM 12LL
#define STARSTRUCK_SYSCALL_EFAULT 14LL
#define STARSTRUCK_SYSCALL_EINVAL 22LL
#define STARSTRUCK_SYSCALL_ENOSYS 38LL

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
    default:
        result = -STARSTRUCK_SYSCALL_ENOSYS;
        break;
    }

    frame->rax = (uint64_t)result;
    return 1;
}
