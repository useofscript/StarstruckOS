#include "task_runtime.h"

#include <assert.h>
#include <stdio.h>
#include <stdint.h>

/* The host Rust static library also contains task-context code; this test
 * supplies the unrelated xstate and assembly symbols without executing them. */
uint32_t starstruck_x64_xstate_mode = 0U;
uint32_t starstruck_x64_xstate_area_size = 512U;
uint64_t starstruck_x64_xstate_mask = 3U;

/* The Rust kernel is built with panic=abort; no unwinder is provided. */
void rust_eh_personality(void)
{
}

void starstruck_x64_task_start(void)
{
}

void starstruck_x64_task_context_switch_asm(void *current, const void *next)
{
    (void)current;
    (void)next;
}

/* This test exercises only the task manager. Stub the task-runtime resource
 * boundary pulled into the host Rust archive; no runtime API is called here. */
int starstruck_vrange_validate(const struct starstruck_vrange_allocator *ranges)
{
    (void)ranges;
    return 1;
}

int starstruck_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out)
{
    (void)allocator;
    (void)page_count;
    (void)virtual_base_out;
    return 1;
}

int starstruck_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count)
{
    (void)allocator;
    (void)virtual_base;
    (void)page_count;
    return 1;
}

int starstruck_pmm_validate(const struct starstruck_pmm *pmm)
{
    (void)pmm;
    return 1;
}

void starstruck_kernel_stack_backing_init(
    struct starstruck_kernel_stack_backing *backing)
{
    (void)backing;
}

int starstruck_kernel_stack_backing_validate(
    const struct starstruck_kernel_stack_backing *backing,
    const struct starstruck_vrange_allocator *ranges)
{
    (void)backing;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_backing_reserve(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t usable_stack_pages)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    (void)usable_stack_pages;
    return 1;
}

int starstruck_kernel_stack_backing_release(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    return 1;
}

int starstruck_x64_task_context_initialize(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit)
{
    (void)context;
    (void)stack_base;
    (void)stack_size;
    (void)entry;
    (void)argument;
    (void)on_exit;
    return 1;
}

int starstruck_x64_task_context_valid(
    const struct starstruck_x64_task_context *context)
{
    (void)context;
    return 1;
}
int starstruck_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages)
{
    (void)stack;
    (void)ranges;
    (void)usable_stack_pages;
    return 1;
}

int starstruck_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_pmm_alloc_page(
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out)
{
    (void)pmm;
    (void)physical_address_out;
    return 1;
}

int starstruck_pmm_free_page(struct starstruck_pmm *pmm, uint64_t physical_address)
{
    (void)pmm;
    (void)physical_address;
    return 1;
}

int starstruck_vmm_map_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

int starstruck_vmm_unmap_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

static void test_round_robin_and_yield(void)
{
    struct starstruck_task_manager manager;
    uint64_t first, second, selected = 0U;
    assert(starstruck_task_manager_init(&manager, 4U));
    assert(starstruck_task_create(&manager, &first));
    assert(starstruck_task_create(&manager, &second));
    assert(first != second);
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == first);
    assert(!starstruck_task_schedule_next(&manager, &selected));
    assert(starstruck_task_yield_current(&manager));
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == second);
    assert(starstruck_task_yield_current(&manager));
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == first);
    assert(starstruck_task_manager_validate(&manager));
}

static void test_block_wake_and_terminate(void)
{
    struct starstruck_task_manager manager;
    uint64_t blocked, ready, selected = 0U;
    const struct starstruck_task *task;

    assert(starstruck_task_manager_init(&manager, 3U));
    assert(starstruck_task_create(&manager, &blocked));
    assert(starstruck_task_create(&manager, &ready));
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == blocked);
    assert(starstruck_task_block_current(&manager));
    task = starstruck_task_find(&manager, blocked);
    assert(task != NULL && task->state == STARSTRUCK_TASK_BLOCKED);
    assert(!starstruck_task_wake(&manager, ready));
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == ready);
    assert(starstruck_task_terminate_current(&manager));
    assert(starstruck_task_reap(&manager, ready));
    assert(starstruck_task_wake(&manager, blocked));
    assert(starstruck_task_terminate(&manager, blocked));
    assert(starstruck_task_reap(&manager, blocked));
    assert(starstruck_task_manager_validate(&manager));
}

static void test_capacity_and_invalid_transitions(void)
{
    struct starstruck_task_manager manager;
    uint64_t first, second, selected = 0U;

    assert(!starstruck_task_manager_init(&manager, 0U));
    assert(!starstruck_task_manager_init(&manager, STARSTRUCK_TASK_MAX_COUNT + 1U));
    assert(starstruck_task_manager_init(&manager, 1U));
    assert(starstruck_task_create(&manager, &first));
    assert(!starstruck_task_create(&manager, &second));
    assert(!starstruck_task_wake(&manager, first));
    /* READY tasks may be terminated externally and then reaped. */
    assert(starstruck_task_terminate(&manager, first));
    assert(starstruck_task_reap(&manager, first));
    assert(!starstruck_task_find(&manager, first));
    /* Reuse the slot, but never reuse the task ID. */
    assert(starstruck_task_create(&manager, &second));
    assert(second > first);
    assert(!starstruck_task_create(&manager, &first));
    assert(starstruck_task_schedule_next(&manager, &selected));
    assert(selected == second);
    assert(!starstruck_task_terminate(&manager, second));
    assert(starstruck_task_yield_current(&manager));
    assert(starstruck_task_terminate(&manager, second));
    assert(starstruck_task_reap(&manager, second));
    assert(starstruck_task_manager_validate(&manager));
}

int main(void)
{
    test_round_robin_and_yield();
    test_block_wake_and_terminate();
    test_capacity_and_invalid_transitions();
    puts("task lifecycle tests passed.");
    return 0;
}
