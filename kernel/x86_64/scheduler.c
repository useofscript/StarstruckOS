#include "scheduler.h"
#include "address_space.h"
#include "user_process.h"

#include <stddef.h>

static struct starstruck_x64_scheduler *active_scheduler;

static void scheduler_trap(void) __attribute__((noreturn));

static void scheduler_trap(void)
{
    __builtin_trap();
}

static uint64_t scheduler_irq_save_disable(void)
{
#if defined(STARSTRUCK_SCHEDULER_FREESTANDING)
    uint64_t flags;
    __asm__ __volatile__(
        "pushfq\n\t"
        "popq %0\n\t"
        "cli"
        : "=r"(flags)
        :
        : "cc", "memory");
    return flags;
#else
    return 0U;
#endif
}

static void scheduler_irq_restore(uint64_t flags)
{
#if defined(STARSTRUCK_SCHEDULER_FREESTANDING)
    if ((flags & (1ULL << 9)) != 0U)
        __asm__ __volatile__("sti" ::: "cc", "memory");
#else
    (void)flags;
#endif
}

static void scheduler_irq_enable(void)
{
#if defined(STARSTRUCK_SCHEDULER_FREESTANDING)
    __asm__ __volatile__("sti" ::: "memory");
#endif
}

static void scheduler_load_cr3(uint64_t root_physical_address)
{
#if defined(STARSTRUCK_SCHEDULER_FREESTANDING)
    __asm__ __volatile__(
        "mov %0, %%cr3"
        :
        : "r"(root_physical_address)
        : "memory");
#else
    (void)root_physical_address;
#endif
}

static int scheduler_task_stack_is_inactive(
    const struct starstruck_x64_scheduler *scheduler,
    const struct starstruck_x64_scheduler_task *task)
{
    size_t i;
    if (scheduler == NULL || task == NULL || task->context == NULL)
        return 0;
    for (i = 0U; i < STARSTRUCK_TASK_RUNTIME_MAX_COUNT; ++i) {
        if (&scheduler->runtime->slots[i].context == task->context)
            return scheduler->runtime->slots[i].execution_active == 0U;
    }
    return 0;
}

static void scheduler_copy_user_process_snapshot(
    struct starstruck_x64_user_process *destination,
    const struct starstruck_x64_user_process *source)
{
    size_t i;
    volatile uint8_t *to = (volatile uint8_t *)destination;
    const volatile uint8_t *from = (const volatile uint8_t *)source;
    for (i = 0U; i < sizeof(*destination); ++i)
        to[i] = from[i];
}

static int scheduler_bound_user_process_valid(
    const struct starstruck_x64_scheduler_task *task)
{
    return task != NULL && task->user_process != NULL &&
        starstruck_x64_user_process_matches_snapshot(
            task->user_process, &task->user_process_snapshot) &&
        starstruck_x64_user_process_validate(task->user_process);
}

static size_t scheduler_task_index(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    size_t i;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler->tasks[i].occupied != 0U &&
            scheduler->tasks[i].id == task_id)
            return i;
    }
    return STARSTRUCK_X64_SCHEDULER_MAX_TASKS;
}

static int scheduler_complete_pending_switch(
    struct starstruck_x64_scheduler *scheduler)
{
    uint64_t outgoing_id = scheduler->pending_outgoing_id;
    if (outgoing_id == STARSTRUCK_TASK_INVALID_ID)
        return 1;
    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_task_runtime_mark_switched_off(
            scheduler->runtime, outgoing_id))
        return 0;
    return 1;
}

static int scheduler_select_task(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_task_context **context_out,
    struct starstruck_x64_scheduler_task **task_out)
{
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;
    const struct starstruck_x64_task_context *context;
    size_t index;

    uint64_t held[STARSTRUCK_X64_SCHEDULER_MAX_TASKS];
    size_t held_count = 0U, i;

    if (context_out == NULL || task_out == NULL)
        return 0;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler->tasks[i].occupied != 0U &&
            (scheduler->tasks[i].suspended != 0U ||
             scheduler->tasks[i].throttled != 0U))
            held[held_count++] = scheduler->tasks[i].id;
    }
    if (!starstruck_task_runtime_select_next_excluding(
            scheduler->runtime, held, held_count, &task_id))
        return 0;
    context = starstruck_task_runtime_context(scheduler->runtime, task_id);
    index = scheduler_task_index(scheduler, task_id);
    if (context == NULL || index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        scheduler_trap();
    *task_out = &scheduler->tasks[index];
    if ((*task_out)->context != context)
        scheduler_trap();
    if ((*task_out)->user_process != NULL &&
        !scheduler_bound_user_process_valid(*task_out))
        scheduler_trap();
    *context_out = (*task_out)->context;
    return 1;
}

static int scheduler_apply_rsp0(
    const struct starstruck_x64_scheduler *scheduler,
    const struct starstruck_x64_task_context *context)
{
    if (scheduler->tss_configured == 0U)
        return 1;
    if (scheduler->tss == NULL || context == NULL)
        return 0;
    return starstruck_tss_configure_rsp0(
        scheduler->tss, context->stack_base, context->stack_size);
}

static int scheduler_stack_is_shared_kernel_range(
    const struct starstruck_x64_task_context *context)
{
    uint64_t reservation_base, reservation_end;
    uint64_t first_pml4, last_pml4;

    if (context == NULL ||
        context->stack_base < STARSTRUCK_VMM_PAGE_SIZE ||
        context->stack_size == 0U ||
        context->stack_size > UINT64_MAX - STARSTRUCK_VMM_PAGE_SIZE ||
        context->stack_base > UINT64_MAX - context->stack_size -
            STARSTRUCK_VMM_PAGE_SIZE)
        return 0;

    reservation_base = context->stack_base - STARSTRUCK_VMM_PAGE_SIZE;
    reservation_end = context->stack_base + context->stack_size +
        STARSTRUCK_VMM_PAGE_SIZE;
    if (reservation_base < STARSTRUCK_ADDRESS_SPACE_USER_LIMIT &&
        STARSTRUCK_ADDRESS_SPACE_USER_BASE < reservation_end)
        return 0;

    first_pml4 = (reservation_base >> 39) & 0x1FFU;
    last_pml4 = ((reservation_end - 1U) >> 39) & 0x1FFU;
    if (first_pml4 != last_pml4 ||
        (first_pml4 >= 224U && first_pml4 <= 255U))
        return 0;
    return 1;
}

static int scheduler_apply_context(
    struct starstruck_x64_scheduler *scheduler,
    const struct starstruck_x64_task_context *context,
    struct starstruck_address_space *address_space)
{
    uint64_t target_root;

    if (scheduler->cr3_switching_enabled == 0U)
        return address_space == NULL && scheduler_apply_rsp0(scheduler, context);
    if (scheduler->kernel_vmm == NULL)
        return 0;

    if (address_space != NULL) {
        if (!scheduler_stack_is_shared_kernel_range(context) ||
            address_space->vmm.root_physical_address ==
                scheduler->kernel_vmm->root_physical_address ||
            address_space->kernel_vmm != scheduler->kernel_vmm ||
            address_space->pmm != scheduler->runtime->pmm ||
            !starstruck_address_space_validate(address_space))
            return 0;
        target_root = address_space->vmm.root_physical_address;
    } else {
        target_root = scheduler->kernel_vmm->root_physical_address;
    }

    if ((target_root & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        !scheduler_apply_rsp0(scheduler, context))
        return 0;
    if (target_root != scheduler->active_cr3) {
        scheduler_load_cr3(target_root);
        scheduler->active_cr3 = target_root;
    }
    return 1;
}

static uint64_t scheduler_task_entry(void *argument)
{
    struct starstruck_x64_scheduler_task *task =
        (struct starstruck_x64_scheduler_task *)argument;
    struct starstruck_x64_scheduler *scheduler;
    if (task == NULL || task->occupied == 0U ||
        task->scheduler == NULL || task->entry == NULL)
        scheduler_trap();
    scheduler = task->scheduler;
    if (scheduler != active_scheduler || scheduler->initialized == 0U)
        scheduler_trap();
    if (task->user_process != NULL &&
        !scheduler_bound_user_process_valid(task))
        scheduler_trap();
    scheduler->current = task;
    scheduler->current_task_id = task->id;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    scheduler_irq_enable();
    return task->entry(task->argument);
}

static void scheduler_terminate_current(int require_private_address_space)
    __attribute__((noreturn));

static void scheduler_terminate_current(int require_private_address_space)
{
    struct starstruck_x64_scheduler *scheduler = active_scheduler;
    struct starstruck_x64_scheduler_task *outgoing;
    struct starstruck_x64_scheduler_task *next_task = NULL;
    struct starstruck_x64_task_context *next_context = NULL;

    if (scheduler == NULL || scheduler->initialized == 0U ||
        scheduler->current == NULL ||
        scheduler->current_task_id != scheduler->current->id)
        scheduler_trap();

    outgoing = scheduler->current;
    if (require_private_address_space != 0 &&
        (outgoing->address_space == NULL ||
         scheduler->cr3_switching_enabled == 0U ||
         scheduler->kernel_vmm == NULL ||
         scheduler->active_cr3 !=
             outgoing->address_space->vmm.root_physical_address ||
         !starstruck_address_space_validate(outgoing->address_space)))
        scheduler_trap();

    (void)scheduler_irq_save_disable();
    if (!starstruck_task_runtime_terminate_current(scheduler->runtime))
        scheduler_trap();

    scheduler->pending_outgoing_id = outgoing->id;
    if (scheduler_select_task(scheduler, &next_context, &next_task)) {
        if (!scheduler_apply_context(
                scheduler, next_context, next_task->address_space) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, next_context))
            scheduler_trap();
    } else {
        if (!scheduler_apply_context(
                scheduler, &scheduler->bootstrap_context, NULL) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, &scheduler->bootstrap_context))
            scheduler_trap();
    }

    /* A terminated task must never resume after its stack is switched off. */
    scheduler_trap();
}

static void scheduler_task_exit(uint64_t result)
    __attribute__((noreturn));

static void scheduler_task_exit(uint64_t result)
{
    (void)result;
    scheduler_terminate_current(0);
}

void starstruck_x64_scheduler_exit_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t status)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->current == NULL ||
        scheduler->current->user_process == NULL ||
        scheduler->current_task_id != scheduler->current->id ||
        !scheduler_bound_user_process_valid(scheduler->current))
        scheduler_trap();
    scheduler->current->exit_status = status;
    scheduler->current->exit_status_valid = 1U;
    scheduler_terminate_current(1);
}

int starstruck_x64_scheduler_enter_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    uint64_t kernel_root;

    if (section == NULL)
        return 0;
    section->active = 0U;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->kernel_vmm == NULL)
        return 0;
    kernel_root = scheduler->kernel_vmm->root_physical_address;
    section->interrupt_flags = scheduler_irq_save_disable();
    section->saved_root = scheduler->active_cr3;
    if (scheduler->active_cr3 != kernel_root) {
        scheduler_load_cr3(kernel_root);
        scheduler->active_cr3 = kernel_root;
    }
    section->active = 1U;
    return 1;
}

void starstruck_x64_scheduler_leave_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    if (scheduler == NULL || section == NULL || section->active != 1U)
        return;
    if (scheduler->active_cr3 != section->saved_root) {
        scheduler_load_cr3(section->saved_root);
        scheduler->active_cr3 = section->saved_root;
    }
    section->active = 0U;
    scheduler_irq_restore(section->interrupt_flags);
}

int starstruck_x64_scheduler_get_exit_status(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t *status_out)
{
    size_t index;
    const struct starstruck_x64_scheduler_task *task;
    const struct starstruck_task *runtime_task;

    if (scheduler == NULL || status_out == NULL ||
        scheduler != active_scheduler || scheduler->initialized == 0U ||
        scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id != STARSTRUCK_TASK_INVALID_ID)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;
    task = &scheduler->tasks[index];
    runtime_task = starstruck_task_find(&scheduler->runtime->manager, task_id);
    if (task->occupied == 0U || task->exit_status_valid != 1U ||
        runtime_task == NULL || runtime_task->state != STARSTRUCK_TASK_ZOMBIE)
        return 0;
    *status_out = task->exit_status;
    return 1;
}

void starstruck_x64_scheduler_fault_current(
    struct starstruck_x64_scheduler *scheduler)
{
    if (scheduler != active_scheduler)
        scheduler_trap();
    scheduler_terminate_current(1);
}

int starstruck_x64_scheduler_init(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_task_runtime *runtime,
    uint64_t bootstrap_stack_base,
    uint64_t bootstrap_stack_size)
{
    size_t i;
    if (scheduler == NULL || runtime == NULL ||
        !starstruck_task_runtime_validate(runtime) ||
        (active_scheduler != NULL && active_scheduler != scheduler))
        return 0;

    for (i = 0U; i < sizeof(*scheduler); ++i)
        ((uint8_t *)scheduler)[i] = 0U;
    if (!starstruck_x64_task_context_prepare_current(
            &scheduler->bootstrap_context,
            bootstrap_stack_base,
            bootstrap_stack_size))
        return 0;

    scheduler->runtime = runtime;
    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    scheduler->current_task_id = STARSTRUCK_TASK_INVALID_ID;
    scheduler->slice_task_id = STARSTRUCK_TASK_INVALID_ID;
    scheduler->cpu_window_length = STARSTRUCK_X64_CPU_WINDOW_TICKS;
    scheduler->cpu_window_start = 0U;
    scheduler->throttles = 0U;
    scheduler->initialized = 1U;
    active_scheduler = scheduler;
    return 1;
}

int starstruck_x64_scheduler_configure_tss(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_tss *tss)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || tss == NULL ||
        scheduler->tss_configured != 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID ||
        !starstruck_tss_configure_rsp0(
            tss,
            scheduler->bootstrap_context.stack_base,
            scheduler->bootstrap_context.stack_size))
        return 0;

    scheduler->tss = tss;
    scheduler->tss_configured = 1U;
    return 1;
}

int starstruck_x64_scheduler_configure_kernel_vmm(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_vmm *kernel_vmm)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->tss_configured == 0U ||
        scheduler->cr3_switching_enabled != 0U || kernel_vmm == NULL ||
        kernel_vmm != scheduler->runtime->vmm ||
        scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID ||
        !starstruck_vmm_validate(kernel_vmm))
        return 0;

#if defined(STARSTRUCK_SCHEDULER_FREESTANDING)
    {
        uint64_t current_cr3;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(current_cr3) : : "memory");
        if ((current_cr3 & 0x000FFFFFFFFFF000ULL) !=
            kernel_vmm->root_physical_address)
            return 0;
    }
#endif

    scheduler->kernel_vmm = kernel_vmm;
    scheduler->active_cr3 = kernel_vmm->root_physical_address;
    scheduler->cr3_switching_enabled = 1U;
    return 1;
}

int starstruck_x64_scheduler_create(
    struct starstruck_x64_scheduler *scheduler,
    starstruck_x64_task_entry entry,
    void *argument,
    uint64_t *task_id_out)
{
    size_t i, slot_index;
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;
    struct starstruck_x64_scheduler_task *task;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || entry == NULL ||
        !starstruck_task_runtime_validate(scheduler->runtime))
        return 0;

    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler->tasks[i].occupied == 0U)
            break;
    }
    if (i == STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;

    task = &scheduler->tasks[i];
    task->scheduler = scheduler;
    task->entry = entry;
    task->argument = argument;
    task->address_space = NULL;
    task->user_process = NULL;
    task->exit_status = 0U;
    task->wake_at_tick = 0U;
    task->woke_by_deadline = 0U;
    task->suspended = 0U;
    task->cpu_ticks = 0U;
    task->cpu_share = 0U;
    task->window_ticks = 0U;
    task->throttled = 0U;
    task->exit_status_valid = 0U;
    task->occupied = 1U;

    if (!starstruck_task_runtime_create(
            scheduler->runtime,
            scheduler_task_entry,
            task,
            scheduler_task_exit,
            &task_id)) {
        if (task_id == STARSTRUCK_TASK_INVALID_ID) {
            for (slot_index = 0U; slot_index < sizeof(*task); ++slot_index)
                ((uint8_t *)task)[slot_index] = 0U;
        } else {
            task->id = task_id;
            slot_index = scheduler_task_index(scheduler, task_id);
            (void)slot_index;
            for (slot_index = 0U;
                 slot_index < scheduler->runtime->manager.capacity;
                 ++slot_index) {
                if (scheduler->runtime->manager.tasks[slot_index].id == task_id) {
                    task->context = &scheduler->runtime->slots[slot_index].context;
                    break;
                }
            }
            *task_id_out = task_id;
        }
        return 0;
    }

    task->id = task_id;
    slot_index = STARSTRUCK_TASK_RUNTIME_MAX_COUNT;
    for (i = 0U; i < scheduler->runtime->manager.capacity; ++i) {
        if (scheduler->runtime->manager.tasks[i].id == task_id) {
            slot_index = i;
            break;
        }
    }
    if (slot_index >= scheduler->runtime->manager.capacity)
        scheduler_trap();
    task->context = &scheduler->runtime->slots[slot_index].context;
    *task_id_out = task_id;
    return 1;
}

int starstruck_x64_scheduler_create_in_address_space(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_address_space *address_space,
    starstruck_x64_task_entry entry,
    void *argument,
    uint64_t *task_id_out)
{
    size_t index;
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U ||
        scheduler->cr3_switching_enabled == 0U ||
        scheduler->kernel_vmm == NULL ||
        address_space == NULL || entry == NULL ||
        address_space->vmm.root_physical_address ==
            scheduler->kernel_vmm->root_physical_address ||
        address_space->kernel_vmm != scheduler->kernel_vmm ||
        address_space->pmm != scheduler->runtime->pmm ||
        !starstruck_address_space_validate(address_space))
        return 0;

    if (!starstruck_x64_scheduler_create(
            scheduler, entry, argument, &task_id)) {
        *task_id_out = task_id;
        return 0;
    }

    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        scheduler_trap();

    /* Stack allocation may add lower-level mappings under a shared kernel PML4 entry. */
    if (!scheduler_stack_is_shared_kernel_range(
            scheduler->tasks[index].context) ||
        !starstruck_address_space_validate(address_space) ||
        !starstruck_address_space_retain(address_space)) {
        if (!starstruck_task_runtime_terminate(scheduler->runtime, task_id))
            scheduler_trap();
        if (starstruck_x64_scheduler_reap(scheduler, task_id))
            *task_id_out = STARSTRUCK_TASK_INVALID_ID;
        else
            *task_id_out = task_id;
        return 0;
    }

    scheduler->tasks[index].address_space = address_space;
    *task_id_out = task_id;
    return 1;
}

int starstruck_x64_scheduler_create_user_process(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    starstruck_x64_task_entry kernel_entry,
    void *argument,
    uint64_t *task_id_out)
{
    size_t index;
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (scheduler == NULL || process == NULL || kernel_entry == NULL ||
        !starstruck_x64_user_process_is_unbound(process))
        return 0;

    if (!starstruck_x64_scheduler_create_in_address_space(
            scheduler, starstruck_x64_user_process_address_space(process),
            kernel_entry, argument, &task_id)) {
        *task_id_out = task_id;
        return 0;
    }

    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        scheduler_trap();

    {
        struct starstruck_x64_task_context *context =
            scheduler->tasks[index].context;
        uint64_t stack_end;
        if (context == NULL ||
            context->stack_size <= STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE ||
            context->stack_size - STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE <
                STARSTRUCK_X64_TASK_CONTEXT_STACK_MINIMUM ||
            context->stack_size > UINT64_MAX - context->stack_base) {
            if (!starstruck_task_runtime_terminate(scheduler->runtime, task_id))
                scheduler_trap();
            if (starstruck_x64_scheduler_reap(scheduler, task_id))
                *task_id_out = STARSTRUCK_TASK_INVALID_ID;
            else
                *task_id_out = task_id;
            return 0;
        }
        stack_end = context->stack_base + context->stack_size;
        context->rsp = stack_end -
            STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE - 8U;
        if (!starstruck_x64_task_context_valid(context)) {
            if (!starstruck_task_runtime_terminate(scheduler->runtime, task_id))
                scheduler_trap();
            if (starstruck_x64_scheduler_reap(scheduler, task_id))
                *task_id_out = STARSTRUCK_TASK_INVALID_ID;
            else
                *task_id_out = task_id;
            return 0;
        }
    }

    if (!starstruck_x64_user_process_bind_task(process, scheduler, task_id)) {
        if (!starstruck_task_runtime_terminate(scheduler->runtime, task_id))
            scheduler_trap();
        if (starstruck_x64_scheduler_reap(scheduler, task_id))
            *task_id_out = STARSTRUCK_TASK_INVALID_ID;
        else
            *task_id_out = task_id;
        return 0;
    }

    scheduler->tasks[index].user_process = process;
    scheduler_copy_user_process_snapshot(
        &scheduler->tasks[index].user_process_snapshot, process);
    *task_id_out = task_id;
    return 1;
}

int starstruck_x64_scheduler_run(
    struct starstruck_x64_scheduler *scheduler)
{
    struct starstruck_x64_scheduler_task *next_task = NULL;
    struct starstruck_x64_task_context *next_context = NULL;
    uint64_t interrupt_flags;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID)
        return 0;
    interrupt_flags = scheduler_irq_save_disable();
    if (!scheduler_select_task(scheduler, &next_context, &next_task)) {
        scheduler_irq_restore(interrupt_flags);
        return 0;
    }
    if (!scheduler_apply_context(
            scheduler, next_context, next_task->address_space))
        scheduler_trap();

    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_x64_task_context_switch(
            &scheduler->bootstrap_context, next_context))
        scheduler_trap();

    scheduler->current = NULL;
    scheduler->current_task_id = STARSTRUCK_TASK_INVALID_ID;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    scheduler_irq_restore(interrupt_flags);
    return 1;
}

static int scheduler_switch_from_current(
    struct starstruck_x64_scheduler *scheduler,
    int block,
    int to_bootstrap)
{
    struct starstruck_x64_scheduler_task *outgoing, *next_task = NULL;
    struct starstruck_x64_task_context *next_context = NULL;
    uint64_t interrupt_flags;
    int transitioned;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current == NULL ||
        scheduler->current_task_id != scheduler->current->id)
        return 0;
    interrupt_flags = scheduler_irq_save_disable();
    outgoing = scheduler->current;
    transitioned = block
        ? starstruck_task_runtime_block_current(scheduler->runtime)
        : starstruck_task_runtime_yield_current(scheduler->runtime);
    if (!transitioned) {
        scheduler_irq_restore(interrupt_flags);
        return 0;
    }

    scheduler->pending_outgoing_id = outgoing->id;
    if (!to_bootstrap &&
        scheduler_select_task(scheduler, &next_context, &next_task)) {
        if (!scheduler_apply_context(
                scheduler, next_context, next_task->address_space) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, next_context))
            scheduler_trap();
    } else {
        if (!scheduler_apply_context(
                scheduler, &scheduler->bootstrap_context, NULL) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, &scheduler->bootstrap_context))
            scheduler_trap();
    }

    /* This continuation runs only after this task has been selected again. */
    scheduler->current = outgoing;
    scheduler->current_task_id = outgoing->id;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    scheduler_irq_restore(interrupt_flags);
    return 1;
}

int starstruck_x64_scheduler_yield_current(
    struct starstruck_x64_scheduler *scheduler)
{
    return scheduler_switch_from_current(scheduler, 0, 0);
}

int starstruck_x64_scheduler_kill_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t status)
{
    struct starstruck_x64_scheduler_task *task;
    const struct starstruck_task *runtime_task;
    uint64_t interrupt_flags;
    size_t index;
    int ended = 0;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U ||
        task_id == STARSTRUCK_TASK_INVALID_ID ||
        task_id == scheduler->current_task_id)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;
    task = &scheduler->tasks[index];
    if (task->user_process == NULL)
        return 0;
    interrupt_flags = scheduler_irq_save_disable();
    runtime_task = starstruck_task_find(&scheduler->runtime->manager, task_id);
    if (runtime_task != NULL && runtime_task->state == STARSTRUCK_TASK_ZOMBIE) {
        ended = 1;
    } else if (starstruck_task_runtime_terminate(scheduler->runtime, task_id)) {
        /* Its stack is switched off; its saved frame is never resumed. */
        task->exit_status = status;
        task->exit_status_valid = 1U;
        task->wake_at_tick = 0U;
        if (scheduler->slice_task_id == task_id) {
            scheduler->slice_task_id = STARSTRUCK_TASK_INVALID_ID;
            scheduler->slice_ticks = 0U;
        }
        ended = 1;
    }
    scheduler_irq_restore(interrupt_flags);
    return ended;
}

int starstruck_x64_scheduler_timer_tick(
    struct starstruck_x64_scheduler *scheduler,
    int interrupted_user)
{
    struct starstruck_x64_scheduler_task *task;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || interrupted_user == 0)
        return 0;
    task = scheduler->current;
    if (task == NULL || task->user_process == NULL ||
        scheduler->current_task_id != task->id ||
        scheduler->pending_outgoing_id != STARSTRUCK_TASK_INVALID_ID)
        return 0;
    ++task->cpu_ticks;
    /* Over its budget for this window: it waits for the next one. */
    if (task->cpu_share != 0U && ++task->window_ticks >= task->cpu_share) {
        task->throttled = 1U;
        ++scheduler->throttles;
        scheduler->slice_task_id = STARSTRUCK_TASK_INVALID_ID;
        scheduler->slice_ticks = 0U;
        return scheduler_switch_from_current(scheduler, 0, 1);
    }
    /* The count starts again whenever the tick finds another task running. */
    if (scheduler->slice_task_id != task->id) {
        scheduler->slice_task_id = task->id;
        scheduler->slice_ticks = 0U;
    }
    if (++scheduler->slice_ticks < STARSTRUCK_X64_SCHEDULER_SLICE_TICKS)
        return 0;
    scheduler->slice_ticks = 0U;
    scheduler->slice_task_id = STARSTRUCK_TASK_INVALID_ID;
    ++scheduler->preemptions;
    /*
     * Back to the bootstrap (idle) context rather than straight to another
     * task: it polls input, wakes the desktop and runs the next ready task in
     * turn, so it gets the processor at least once per slice.
     */
    return scheduler_switch_from_current(scheduler, 0, 1);
}

int starstruck_x64_scheduler_block_current(
    struct starstruck_x64_scheduler *scheduler)
{
    return scheduler_switch_from_current(scheduler, 1, 0);
}

int starstruck_x64_scheduler_set_cpu_share(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint32_t share)
{
    size_t index;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || task_id == STARSTRUCK_TASK_INVALID_ID ||
        share > scheduler->cpu_window_length)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS ||
        scheduler->tasks[index].occupied == 0U ||
        scheduler->tasks[index].user_process == NULL)
        return 0;
    scheduler->tasks[index].cpu_share = share;
    if (share == 0U)
        scheduler->tasks[index].throttled = 0U;
    return 1;
}

int starstruck_x64_scheduler_roll_cpu_window(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick)
{
    int released = 0;
    size_t i;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL ||
        now_tick - scheduler->cpu_window_start < scheduler->cpu_window_length)
        return 0;
    scheduler->cpu_window_start = now_tick;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        scheduler->tasks[i].window_ticks = 0U;
        if (scheduler->tasks[i].throttled != 0U) {
            scheduler->tasks[i].throttled = 0U;
            ++released;
        }
    }
    return released;
}

int starstruck_x64_scheduler_cpu_ticks(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t *ticks_out)
{
    size_t index;

    if (ticks_out != NULL)
        *ticks_out = 0U;
    if (scheduler == NULL || ticks_out == NULL || scheduler->initialized == 0U ||
        task_id == STARSTRUCK_TASK_INVALID_ID)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS ||
        scheduler->tasks[index].occupied == 0U)
        return 0;
    *ticks_out = scheduler->tasks[index].cpu_ticks;
    return 1;
}

static int scheduler_set_suspended(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint8_t suspended)
{
    struct starstruck_x64_scheduler_task *task;
    const struct starstruck_task *runtime_task;
    size_t index;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U ||
        task_id == STARSTRUCK_TASK_INVALID_ID ||
        task_id == scheduler->current_task_id)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;
    task = &scheduler->tasks[index];
    runtime_task = starstruck_task_find(&scheduler->runtime->manager, task_id);
    if (task->occupied == 0U || task->user_process == NULL ||
        runtime_task == NULL || runtime_task->state == STARSTRUCK_TASK_ZOMBIE)
        return 0;
    task->suspended = suspended;
    return 1;
}

int starstruck_x64_scheduler_suspend_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return scheduler_set_suspended(scheduler, task_id, 1U);
}

int starstruck_x64_scheduler_resume_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return scheduler_set_suspended(scheduler, task_id, 0U);
}

int starstruck_x64_scheduler_block_current_until(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick,
    uint64_t deadline_tick)
{
    struct starstruck_x64_scheduler_task *task;
    uint64_t interrupt_flags;
    int blocked, by_deadline;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current == NULL ||
        deadline_tick == 0U)
        return 0;
    if (deadline_tick <= now_tick)
        return STARSTRUCK_X64_SLEEP_DEADLINE;
    task = scheduler->current;
    /* wake_expired() runs only in the bootstrap context, never in between. */
    interrupt_flags = scheduler_irq_save_disable();
    task->woke_by_deadline = 0U;
    task->wake_at_tick = deadline_tick;
    scheduler_irq_restore(interrupt_flags);
    blocked = scheduler_switch_from_current(scheduler, 1, 0);
    interrupt_flags = scheduler_irq_save_disable();
    by_deadline = task->woke_by_deadline != 0U;
    task->wake_at_tick = 0U;
    task->woke_by_deadline = 0U;
    scheduler_irq_restore(interrupt_flags);
    if (!blocked)
        return 0;
    return by_deadline ? STARSTRUCK_X64_SLEEP_DEADLINE
                       : STARSTRUCK_X64_SLEEP_WOKEN;
}

uint32_t starstruck_x64_scheduler_wake_expired(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick)
{
    uint32_t woken = 0U;
    size_t i;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL)
        return 0U;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        struct starstruck_x64_scheduler_task *task = &scheduler->tasks[i];

        if (task->occupied == 0U || task->wake_at_tick == 0U ||
            task->wake_at_tick > now_tick)
            continue;
        /* Fails when it is not asleep (already woken, not yet run): no harm. */
        if (starstruck_task_runtime_wake(scheduler->runtime, task->id)) {
            task->woke_by_deadline = 1U;
            task->wake_at_tick = 0U;
            ++woken;
        }
    }
    return woken;
}

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U ||
        !starstruck_task_runtime_validate(scheduler->runtime))
        return 0;
    return starstruck_task_runtime_wake(scheduler->runtime, task_id);
}

int starstruck_x64_scheduler_reap(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    size_t index;
    struct starstruck_x64_scheduler_task *task;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;
    task = &scheduler->tasks[index];
    if (!scheduler_task_stack_is_inactive(scheduler, task))
        return 0;
    /*
     * Only a finished task may be reaped. Check before releasing anything: a
     * task that is ready but has not run yet also has an inactive stack, and
     * releasing its address space first would leave it scheduled without one.
     */
    {
        const struct starstruck_task *runtime_task =
            starstruck_task_find(&scheduler->runtime->manager, task_id);
        if (runtime_task == NULL || runtime_task->state != STARSTRUCK_TASK_ZOMBIE)
            return 0;
    }
    if (task->user_process != NULL &&
        (!starstruck_x64_user_process_is_bound_to(
             task->user_process, scheduler, task_id) ||
         (task->address_space != NULL &&
          starstruck_x64_user_process_address_space(task->user_process) !=
              task->address_space)))
        return 0;
    if (task->address_space != NULL) {
        if (scheduler->cr3_switching_enabled == 0U ||
            scheduler->active_cr3 != scheduler->kernel_vmm->root_physical_address)
            return 0;
        if (task->address_space->reference_count == 1U) {
            if (!starstruck_address_space_destroy(task->address_space))
                return 0;
        } else if (!starstruck_address_space_release(task->address_space)) {
            return 0;
        }
        task->address_space = NULL;
    }
    if (!starstruck_task_runtime_reap(scheduler->runtime, task_id))
        return 0;
    if (task->user_process != NULL &&
        !starstruck_x64_user_process_unbind_task(
            task->user_process, scheduler, task_id))
        scheduler_trap();
    for (index = 0U; index < sizeof(*task); ++index)
        ((uint8_t *)task)[index] = 0U;
    return 1;
}
