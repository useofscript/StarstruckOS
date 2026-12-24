#include "scheduler.h"
#include "address_space.h"
#include "handle_table.h"
#include "user_process.h"
#include "user_process_reap.h"
#include "user_process_state.h"
#include "syscall.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define TEST_PAGE_SIZE 4096U
#define TEST_ARENA_PAGES 64U
#define TEST_USER_CODE_PAGE 0x0000700000001000ULL
#define TEST_USER_CODE_ENTRY (TEST_USER_CODE_PAGE + 0x100U)
#define TEST_USER_STACK_PAGE 0x0000700000004000ULL
#define TEST_USER_STACK_TOP (TEST_USER_STACK_PAGE + TEST_PAGE_SIZE)

extern void starstruck_test_call_on_stack(
    uint64_t stack_top,
    void (*callback)(void *),
    void *argument);

static struct starstruck_x64_scheduler scheduler;
static struct starstruck_x64_tss tss;
static uint64_t task_a_id, task_b_id;
static struct starstruck_task_runtime runtime;
static struct starstruck_pmm pmm;
static struct starstruck_vmm vmm;
static struct starstruck_vrange_allocator ranges;
static struct starstruck_address_space test_space;
static struct starstruck_x64_user_process test_user_process;
static struct starstruck_x64_syscall_context syscall_context;
static char syscall_output[16];
static size_t syscall_output_length;
static uint64_t free_before_space;
static struct starstruck_memory_map_entry map;
static struct starstruck_pmm_reservation reservation;
static struct starstruck_pmm_frame_metadata metadata[TEST_ARENA_PAGES]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static uint8_t physical[TEST_ARENA_PAGES * TEST_PAGE_SIZE]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static uint64_t root[TEST_PAGE_SIZE / sizeof(uint64_t)]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static uint8_t tables[STARSTRUCK_VMM_MAX_TABLE_PAGES * TEST_PAGE_SIZE]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static uint8_t bootstrap_stack[64U * 1024U]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static uint8_t stack_arena[TEST_ARENA_PAGES * TEST_PAGE_SIZE]
    __attribute__((aligned(TEST_PAGE_SIZE)));
static volatile uint32_t stage;

static uint64_t task_stack_top(uint64_t task_id)
{
    size_t i;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler.tasks[i].occupied != 0U &&
            scheduler.tasks[i].id == task_id) {
            return scheduler.tasks[i].context->stack_base +
                scheduler.tasks[i].context->stack_size;
        }
    }
    assert(0 && "scheduler task stack not found");
    return 0U;
}

static uint64_t task_a(void *argument)
{
    struct starstruck_x64_kernel_root_section section;
    assert(argument == (void *)(uintptr_t)0xA1U);
    assert(tss.rsp0 == task_stack_top(task_a_id));
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    /* Kernel work on another space runs under the kernel's root, then back. */
    assert(starstruck_x64_scheduler_enter_kernel_root(&scheduler, &section));
    assert(section.active == 1U);
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    starstruck_x64_scheduler_leave_kernel_root(&scheduler, &section);
    assert(section.active == 0U);
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    /* A second leave does nothing. */
    starstruck_x64_scheduler_leave_kernel_root(&scheduler, &section);
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    assert(!starstruck_x64_scheduler_enter_kernel_root(NULL, &section));
    assert(!starstruck_x64_scheduler_enter_kernel_root(&scheduler, NULL));
    assert(stage == 0U);
    stage = 1U;
    assert(starstruck_x64_scheduler_yield_current(&scheduler));
    assert(tss.rsp0 == task_stack_top(task_a_id));
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    assert(stage == 2U);
    stage = 3U;
    return 0xA11CEU;
}

static uint64_t task_b(void *argument)
{
    assert(argument == (void *)(uintptr_t)0xB2U);
    assert(tss.rsp0 == task_stack_top(task_b_id));
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(stage == 1U);
    stage = 2U;
    assert(starstruck_x64_scheduler_yield_current(&scheduler));
    assert(tss.rsp0 == task_stack_top(task_b_id));
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(stage == 3U);
    stage = 4U;
    return 0xB00BU;
}

static uint64_t task_fault(void *argument)
{
    uint64_t *task_id = (uint64_t *)argument;
    assert(task_id != NULL && *task_id != 0U);
    assert(scheduler.current_task_id == *task_id);
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    stage = 7U;
    starstruck_x64_scheduler_fault_current(&scheduler);
}

static int timed_result;

/* Sleeps until tick 12 (now 10), or until woken. */
static uint64_t task_timed(void *argument)
{
    (void)argument;
    /* The bootstrap context alone may wake expired sleepers. */
    assert(starstruck_x64_scheduler_wake_expired(&scheduler, ~0ULL) == 0U);
    assert(!starstruck_x64_scheduler_block_current_until(&scheduler, 10U, 0U));
    assert(starstruck_x64_scheduler_block_current_until(&scheduler, 10U, 10U) ==
        STARSTRUCK_X64_SLEEP_DEADLINE);
    assert(starstruck_x64_scheduler_block_current_until(&scheduler, 10U, 9U) ==
        STARSTRUCK_X64_SLEEP_DEADLINE);
    stage = 20U;
    timed_result = starstruck_x64_scheduler_block_current_until(
        &scheduler, 10U, 12U);
    stage = 21U;
    return 0U;
}

static uint64_t task_block(void *argument)
{
    uint64_t *task_id = (uint64_t *)argument;
    assert(tss.rsp0 == task_stack_top(*task_id));
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    stage = 5U;
    assert(starstruck_x64_scheduler_block_current(&scheduler));
    assert(tss.rsp0 == task_stack_top(*task_id));
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    stage = 6U;
    return *task_id;
}

static int syscall_test_write(void *context, const char *bytes, size_t length)
{
    size_t i;
    if (context != NULL || length > sizeof(syscall_output) - syscall_output_length)
        return 0;
    for (i = 0U; i < length; ++i)
        syscall_output[syscall_output_length + i] = bytes[i];
    syscall_output_length += length;
    return 1;
}

static uint32_t reap_test_release_calls;
static uint32_t reap_test_released_objects;

static void reap_test_release(void *context, uint32_t kind, uint32_t object)
{
    assert(context == NULL);
    assert(kind == 3U || kind == 5U);
    ++reap_test_release_calls;
    reap_test_released_objects += object;
}

static uint64_t task_user_process(void *argument)
{
    assert(argument == &test_user_process);
    assert(scheduler.current != NULL);
    assert(scheduler.current->user_process == &test_user_process);
    assert(starstruck_x64_user_process_matches_snapshot(
        &test_user_process, &scheduler.current->user_process_snapshot));
    assert(starstruck_x64_user_process_state(&test_user_process)->task_bound == 1U);
    assert(tss.rsp0 == task_stack_top(scheduler.current_task_id));
    assert(starstruck_x64_user_process_can_enter(
        &scheduler, &test_user_process));
    {
        uint64_t saved_rsp0 = tss.rsp0;
        tss.rsp0 += 16U;
        assert(!starstruck_x64_user_process_can_enter(
            &scheduler, &test_user_process));
        tss.rsp0 = saved_rsp0;
    }
    assert(starstruck_x64_user_process_state(&test_user_process)->scheduler == &scheduler);
    assert(scheduler.current_task_id == starstruck_x64_user_process_state(&test_user_process)->scheduler_task_id);
    assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
    {
        struct starstruck_x64_interrupt_frame frame = {0};
        frame.vector = STARSTRUCK_X64_SYSCALL_VECTOR;
        frame.instruction_pointer = TEST_USER_CODE_ENTRY;
        frame.code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;
        frame.rflags = 0x202U;
        frame.stack_pointer = TEST_USER_STACK_TOP;
        frame.stack_segment = STARSTRUCK_X64_USER_DATA_SELECTOR;

        frame.rax = STARSTRUCK_X64_SYSCALL_WRITE;
        frame.rdi = 1U;
        frame.rsi = TEST_USER_STACK_PAGE + 16U;
        frame.rdx = 5U;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert((int64_t)frame.rax == 5);
        assert(syscall_output_length == 5U);

        frame.code_segment = 0x08U;
        assert(!starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        frame.code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;

        frame.rax = STARSTRUCK_X64_SYSCALL_WRITE;
        frame.rdi = 3U;
        frame.rsi = TEST_USER_STACK_PAGE + 16U;
        frame.rdx = 5U;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert((int64_t)frame.rax == -9);

        frame.rax = STARSTRUCK_X64_SYSCALL_WRITE;
        frame.rdi = 1U;
        frame.rsi = 0x1234U;
        frame.rdx = 1U;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert((int64_t)frame.rax == -14);

        frame.rax = STARSTRUCK_X64_SYSCALL_WRITE;
        frame.rsi = TEST_USER_STACK_PAGE + 16U;
        frame.rdx = STARSTRUCK_X64_SYSCALL_MAX_WRITE + 1U;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert((int64_t)frame.rax == -22);

        frame.rax = 99U;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert((int64_t)frame.rax == -38);

        /* A program cannot be killed from inside itself. */
        assert(!starstruck_x64_scheduler_kill_user_process(
            &scheduler, scheduler.current_task_id, 1U));

        /* Timer slices: only ring-3 ticks count, and the second one pauses. */
        assert(!starstruck_x64_scheduler_timer_tick(&scheduler, 0));
        assert(!starstruck_x64_scheduler_timer_tick(NULL, 1));
        assert(scheduler.slice_ticks == 0U);
        assert(!starstruck_x64_scheduler_timer_tick(&scheduler, 1));
        assert(scheduler.slice_ticks == 1U);
        assert(scheduler.slice_task_id == scheduler.current_task_id);
        stage = 20U;
        assert(starstruck_x64_scheduler_timer_tick(&scheduler, 1));
        /* Resumed here by the next run, with a fresh slice. */
        assert(stage == 21U);
        assert(scheduler.current != NULL &&
            scheduler.current->user_process == &test_user_process);
        assert(scheduler.active_cr3 == test_space.vmm.root_physical_address);
        assert(tss.rsp0 == task_stack_top(scheduler.current_task_id));
        assert(scheduler.slice_ticks == 0U);
        assert(scheduler.preemptions == 1U);

        stage = 8U;
        frame.rax = STARSTRUCK_X64_SYSCALL_YIELD;
        assert(starstruck_x64_syscall_dispatch(&syscall_context, &frame));
        assert(frame.rax == 0U);
        stage = 9U;

        frame.rax = STARSTRUCK_X64_SYSCALL_EXIT;
        frame.rdi = 0xC0DEU;
        (void)starstruck_x64_syscall_dispatch(&syscall_context, &frame);
    }
    __builtin_trap();
}

static void initialize_runtime(void)
{
    size_t i;
    uint64_t dummy_page = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = TEST_ARENA_PAGES;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    reservation.physical_base = map.physical_base;
    reservation.byte_size = TEST_PAGE_SIZE;

    for (i = 0U; i < sizeof(physical); ++i)
        physical[i] = 0xA5U;
    for (i = 0U; i < sizeof(root); ++i)
        ((uint8_t *)root)[i] = 0U;
    for (i = 0U; i < sizeof(tables); ++i)
        tables[i] = 0xCCU;

    assert(starstruck_pmm_init_with_metadata(
        &pmm, &map, 1U, &reservation, 1U, metadata, TEST_ARENA_PAGES));
    assert(starstruck_vmm_init(
        &vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, STARSTRUCK_VMM_MAX_TABLE_PAGES));
    assert(starstruck_pmm_alloc_page(&pmm, &dummy_page));
    assert(starstruck_vmm_map_page(
        &vmm, &pmm, dummy_page, 0x600000000000ULL));
    assert(starstruck_vmm_unmap_page(
        &vmm, &pmm, dummy_page, 0x600000000000ULL));
    assert(starstruck_pmm_free_page(&pmm, dummy_page));
    assert(starstruck_vrange_init(
        &ranges, (uint64_t)(uintptr_t)stack_arena, sizeof(stack_arena)));
    assert(starstruck_task_runtime_init(
        &runtime, 4U, &ranges, &pmm, &vmm, 4U));
    free_before_space = pmm.free_pages;
    assert(starstruck_address_space_create(&test_space, &vmm, &pmm, 16U));
}

static void run_scheduler_test(void *unused)
{
    uint64_t first = 0U, second = 0U, blocked = 0U;
    uint64_t initial_free = pmm.free_pages;
    (void)unused;

    assert(starstruck_x64_scheduler_init(
        &scheduler, &runtime,
        (uint64_t)(uintptr_t)bootstrap_stack,
        sizeof(bootstrap_stack)));
    assert(starstruck_x64_scheduler_configure_tss(&scheduler, &tss));
    assert(tss.rsp0 == (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)));
    assert(starstruck_x64_scheduler_configure_kernel_vmm(&scheduler, &vmm));
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(starstruck_x64_scheduler_create_in_address_space(
        &scheduler, &test_space, task_a, (void *)(uintptr_t)0xA1U, &first));
    assert(starstruck_x64_scheduler_create(
        &scheduler, task_b, (void *)(uintptr_t)0xB2U, &second));
    assert(first != second);
    task_a_id = first;
    task_b_id = second;
    stage = 0U;
    assert(starstruck_x64_scheduler_run(&scheduler));
    assert(stage == 4U);
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(tss.rsp0 == (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)));
    assert(runtime.manager.tasks[0].state == STARSTRUCK_TASK_ZOMBIE);
    assert(runtime.manager.tasks[1].state == STARSTRUCK_TASK_ZOMBIE);
    assert(starstruck_x64_scheduler_reap(&scheduler, first));
    assert(starstruck_x64_scheduler_reap(&scheduler, second));
    assert(pmm.free_pages == initial_free);
    assert(ranges.allocated_pages == 0U);

    assert(starstruck_x64_scheduler_create_in_address_space(
        &scheduler, &test_space, task_block, &blocked, &blocked));
    stage = 0U;
    assert(starstruck_x64_scheduler_run(&scheduler));
    assert(stage == 5U);
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(tss.rsp0 == (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)));
    assert(starstruck_task_find(&runtime.manager, blocked)->state ==
        STARSTRUCK_TASK_BLOCKED);
    assert(starstruck_x64_scheduler_wake(&scheduler, blocked));
    assert(starstruck_x64_scheduler_run(&scheduler));
    assert(stage == 6U);
    assert(scheduler.active_cr3 == vmm.root_physical_address);
    assert(tss.rsp0 == (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)));
    assert(starstruck_x64_scheduler_reap(&scheduler, blocked));
    assert(pmm.free_pages == initial_free);
    assert(ranges.allocated_pages == 0U);
    assert(starstruck_task_runtime_validate(&runtime));

    /* Timed sleep: the deadline wakes it, and only from tick 12 on. */
    {
        uint64_t timed = 0U;
        assert(starstruck_x64_scheduler_create(
            &scheduler, task_timed, NULL, &timed));
        stage = 0U;
        timed_result = 0;
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 20U);
        assert(starstruck_task_find(&runtime.manager, timed)->state ==
            STARSTRUCK_TASK_BLOCKED);
        assert(starstruck_x64_scheduler_wake_expired(&scheduler, 11U) == 0U);
        assert(starstruck_task_find(&runtime.manager, timed)->state ==
            STARSTRUCK_TASK_BLOCKED);
        assert(starstruck_x64_scheduler_wake_expired(&scheduler, 12U) == 1U);
        assert(starstruck_x64_scheduler_wake_expired(&scheduler, 13U) == 0U);
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 21U);
        assert(timed_result == STARSTRUCK_X64_SLEEP_DEADLINE);
        assert(starstruck_x64_scheduler_reap(&scheduler, timed));

        /* Woken before its deadline: it says so, and the deadline is gone. */
        assert(starstruck_x64_scheduler_create(
            &scheduler, task_timed, NULL, &timed));
        stage = 0U;
        timed_result = 0;
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 20U);
        assert(starstruck_x64_scheduler_wake(&scheduler, timed));
        /* Ready but not yet run: the deadline does not count twice. */
        assert(starstruck_x64_scheduler_wake_expired(&scheduler, 50U) == 0U);
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 21U);
        assert(timed_result == STARSTRUCK_X64_SLEEP_WOKEN);
        assert(starstruck_x64_scheduler_wake_expired(&scheduler, 100U) == 0U);
        assert(starstruck_x64_scheduler_reap(&scheduler, timed));
        assert(pmm.free_pages == initial_free);
        assert(ranges.allocated_pages == 0U);
    }

    /* A faulted private-address-space task is switched off before it is reaped. */
    {
        uint64_t faulted = 0U;
        assert(starstruck_x64_scheduler_create_in_address_space(
            &scheduler, &test_space, task_fault, &faulted, &faulted));
        stage = 0U;
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 7U);
        assert(starstruck_task_find(&runtime.manager, faulted)->state ==
            STARSTRUCK_TASK_ZOMBIE);
        assert(scheduler.active_cr3 == vmm.root_physical_address);
        assert(tss.rsp0 ==
            (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)));
        assert(starstruck_x64_scheduler_reap(&scheduler, faulted));
        assert(test_space.reference_count == 1U);
        assert(pmm.free_pages == initial_free);
        assert(ranges.allocated_pages == 0U);
    }

    /* A prepared process is bound to a scheduler-owned task, then unbound on reap. */
    {
        uint64_t code_physical = 0U;
        uint64_t stack_physical = 0U;
        uint64_t user_task_id = 0U;

        assert(starstruck_address_space_allocate_user_page(
            &test_space, TEST_USER_CODE_PAGE, &code_physical));
        assert(starstruck_address_space_seal_user_page(
            &test_space, TEST_USER_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
        assert(starstruck_address_space_allocate_user_page(
            &test_space, TEST_USER_STACK_PAGE, &stack_physical));
        assert(starstruck_x64_user_process_prepare(
            &test_user_process, &test_space,
            TEST_USER_CODE_ENTRY, TEST_USER_STACK_TOP, 0x202U));
        assert(starstruck_x64_user_process_validate(&test_user_process));
        assert(test_space.reference_count == 2U);
        assert(starstruck_x64_scheduler_create_user_process(
            &scheduler, &test_user_process,
            task_user_process, &test_user_process, &user_task_id));
        assert(starstruck_x64_user_process_state(&test_user_process)->task_bound == 1U);
        assert(starstruck_x64_user_process_state(&test_user_process)->scheduler_task_id == user_task_id);
        {
            uint64_t duplicate_id = STARSTRUCK_TASK_INVALID_ID;
            assert(!starstruck_x64_scheduler_create_user_process(
                &scheduler, &test_user_process,
                task_user_process, &test_user_process, &duplicate_id));
            assert(duplicate_id == STARSTRUCK_TASK_INVALID_ID);
        }
        assert(test_space.reference_count == 3U);
        assert(test_space.execution_bindings == 1U);
        {
            /* The initial frame's code and stack frames are pinned while bound. */
            uint32_t references = 0U, pins = 0U;
            assert(starstruck_pmm_frame_metadata_get(
                &pmm, code_physical, &references, &pins));
            assert(pins == 1U);
            assert(starstruck_pmm_frame_metadata_get(
                &pmm, stack_physical, &references, &pins));
            assert(pins == 1U);
            assert(!starstruck_pmm_free_page(&pmm, code_physical));
            assert(!starstruck_pmm_free_page(&pmm, stack_physical));
        }
        assert(!starstruck_x64_user_process_destroy(&test_user_process));
        {
            uint64_t blocked_page = 0U;
            assert(!starstruck_address_space_allocate_user_page(
                &test_space, 0x0000700000006000ULL, &blocked_page));
            assert(blocked_page == 0U);
            assert(!starstruck_address_space_unmap_user_page(
                &test_space, TEST_USER_CODE_PAGE));
            assert(!starstruck_address_space_seal_user_page(
                &test_space, TEST_USER_STACK_PAGE,
                STARSTRUCK_VMM_USER_ACCESS_READ));
        }
        {
            const uint8_t written = 0x5AU;
            uint8_t read_back = 0U;
            assert(starstruck_address_space_copy_to_user(
                &test_space, TEST_USER_STACK_PAGE + 16U, &written, 1U));
            assert(starstruck_address_space_copy_from_user(
                &test_space, &read_back, TEST_USER_STACK_PAGE + 16U, 1U));
            assert(read_back == written);
        }

        syscall_context.scheduler = &scheduler;
        syscall_context.write = syscall_test_write;
        syscall_context.write_context = NULL;
        syscall_output_length = 0U;
        {
            static const char message[] = "hello";
            assert(starstruck_address_space_copy_to_user(
                &test_space, TEST_USER_STACK_PAGE + 16U,
                message, sizeof(message) - 1U));
        }

        stage = 0U;
        assert(scheduler.preemptions == 0U);
        assert(starstruck_x64_scheduler_run(&scheduler));
        /* The timer paused the program; nothing else was ready. */
        assert(stage == 20U);
        assert(scheduler.current == NULL);
        assert(scheduler.preemptions == 1U);
        assert(starstruck_task_find(&runtime.manager, user_task_id)->state !=
            STARSTRUCK_TASK_ZOMBIE);
        stage = 21U;
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 8U);
        assert(starstruck_x64_user_process_state(&test_user_process)->task_bound == 1U);
        assert(starstruck_x64_scheduler_run(&scheduler));
        assert(stage == 9U);
        assert(syscall_output_length == 5U);
        assert(syscall_output[0] == 'h' && syscall_output[1] == 'e' &&
               syscall_output[2] == 'l' && syscall_output[3] == 'l' &&
               syscall_output[4] == 'o');
        assert(starstruck_task_find(&runtime.manager, user_task_id)->state ==
            STARSTRUCK_TASK_ZOMBIE);
        {
            uint64_t exit_status = 0U;
            assert(starstruck_x64_scheduler_get_exit_status(
                &scheduler, user_task_id, &exit_status));
            assert(exit_status == 0xC0DEU);
        }
        assert(starstruck_x64_scheduler_reap(&scheduler, user_task_id));
        assert(starstruck_x64_user_process_state(&test_user_process)->task_bound == 0U);
        assert(test_space.execution_bindings == 0U);
        {
            /* Reaping drops the execution pins. */
            uint32_t references = 0U, pins = 1U;
            assert(starstruck_pmm_frame_metadata_get(
                &pmm, code_physical, &references, &pins));
            assert(pins == 0U);
            pins = 1U;
            assert(starstruck_pmm_frame_metadata_get(
                &pmm, stack_physical, &references, &pins));
            assert(pins == 0U);
        }
        assert(starstruck_x64_user_process_state(&test_user_process)->scheduler == NULL);
        assert(starstruck_x64_user_process_state(&test_user_process)->scheduler_task_id ==
            STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
        assert(starstruck_x64_user_process_validate(&test_user_process));
        assert(test_space.reference_count == 2U);
        assert(starstruck_x64_user_process_destroy(&test_user_process));
        assert(test_space.reference_count == 1U);

        /*
         * The convenience scheduler API installs the real ring-3 entry
         * trampoline. Terminate before dispatch so this host test verifies
         * binding/reaping without attempting a privileged IRETQ transition.
         */
        {
            struct starstruck_x64_user_process scheduled_process = {0};
            struct starstruck_handle_table handles;
            uint64_t scheduled_task_id = STARSTRUCK_TASK_INVALID_ID;
            uint32_t handle = 0U;
            uint64_t status = 0xFFU;
            int status_valid = -1;

            assert(starstruck_x64_user_process_prepare(
                &scheduled_process, &test_space,
                TEST_USER_CODE_ENTRY, TEST_USER_STACK_TOP, 0x202U));
            assert(starstruck_rust_handle_table_init(&handles) == STARSTRUCK_HANDLE_OK);
            assert(starstruck_x64_user_process_attach_handles(
                &scheduled_process, &handles));
            assert(starstruck_rust_handle_insert(
                &handles, 3U, 1U, 0x33U, &handle) == STARSTRUCK_HANDLE_OK);
            assert(starstruck_rust_handle_insert(
                &handles, 5U, 1U, 0x55U, &handle) == STARSTRUCK_HANDLE_OK);
            assert(starstruck_x64_user_process_schedule(
                &scheduler, &scheduled_process, &scheduled_task_id));
            assert(scheduled_task_id != STARSTRUCK_TASK_INVALID_ID);
            assert(starstruck_x64_user_process_is_bound_to(
                &scheduled_process, &scheduler, scheduled_task_id));
            {
                size_t task_index;
                int found_entry = 0;
                for (task_index = 0U;
                     task_index < STARSTRUCK_X64_SCHEDULER_MAX_TASKS;
                     ++task_index) {
                    if (scheduler.tasks[task_index].occupied != 0U &&
                        scheduler.tasks[task_index].id == scheduled_task_id) {
                        found_entry =
                            scheduler.tasks[task_index].entry != NULL &&
                            scheduler.tasks[task_index].argument ==
                                &scheduled_process;
                        break;
                    }
                }
                assert(found_entry);
            }
            {
                /*
                 * Ready but never run: its stack is inactive, yet it must not
                 * be reaped, and its address-space reference must stay.
                 */
                uint32_t references_before = test_space.reference_count;
                assert(!starstruck_x64_scheduler_reap(
                    &scheduler, scheduled_task_id));
                assert(test_space.reference_count == references_before);
                assert(reap_test_release_calls == 0U);
                assert(starstruck_x64_user_process_reap(
                           &scheduler, &scheduled_process, scheduled_task_id,
                           reap_test_release, NULL, &status, &status_valid) ==
                    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_RUNNING);
                assert(test_space.reference_count == references_before);
                assert(reap_test_release_calls == 0U);
                assert(starstruck_rust_handle_table_validate(&handles) == 2);
                assert(starstruck_x64_user_process_is_bound_to(
                    &scheduled_process, &scheduler, scheduled_task_id));
                /* Open handles need a release callback; nothing changes. */
                assert(starstruck_x64_user_process_reap(
                           &scheduler, &scheduled_process, scheduled_task_id,
                           NULL, NULL, NULL, NULL) ==
                    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_ARGUMENT);
                /* Wrong task id. */
                assert(starstruck_x64_user_process_reap(
                           &scheduler, &scheduled_process, scheduled_task_id + 1U,
                           reap_test_release, NULL, NULL, NULL) ==
                    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_ARGUMENT);
            }
            assert(starstruck_task_runtime_terminate(
                &runtime, scheduled_task_id));
            {
                uint32_t references_before = test_space.reference_count;
                assert(starstruck_x64_user_process_reap(
                           &scheduler, &scheduled_process, scheduled_task_id,
                           reap_test_release, NULL, &status, &status_valid) ==
                    STARSTRUCK_X64_USER_PROCESS_REAP_OK);
                /* Terminated without the exit call: no status reported. */
                assert(status_valid == 0);
                assert(status == 0xFFU);
                assert(reap_test_release_calls == 2U);
                assert(reap_test_released_objects == 0x33U + 0x55U);
                assert(starstruck_rust_handle_table_validate(&handles) == 0);
                assert(!starstruck_x64_user_process_is_prepared(
                    &scheduled_process));
                /* Task binding and process reference are both gone. */
                assert(test_space.reference_count == references_before - 2U);
            }
        }

        /* Killing a program that is ready but not running: it ends with
         * the given status and is reaped as usual. */
        {
            struct starstruck_x64_user_process killed_process = {0};
            uint64_t killed_task_id = STARSTRUCK_TASK_INVALID_ID;
            uint64_t status = 0U;
            int status_valid = 0;

            assert(starstruck_x64_user_process_prepare(
                &killed_process, &test_space,
                TEST_USER_CODE_ENTRY, TEST_USER_STACK_TOP, 0x202U));
            assert(starstruck_x64_user_process_schedule(
                &scheduler, &killed_process, &killed_task_id));
            assert(!starstruck_x64_scheduler_kill_user_process(
                &scheduler, STARSTRUCK_TASK_INVALID_ID, 9U));
            assert(!starstruck_x64_scheduler_kill_user_process(
                &scheduler, killed_task_id + 100U, 9U));
            assert(!starstruck_x64_scheduler_kill_user_process(
                NULL, killed_task_id, 9U));
            assert(!starstruck_x64_scheduler_get_exit_status(
                &scheduler, killed_task_id, &status));
            assert(starstruck_x64_scheduler_kill_user_process(
                &scheduler, killed_task_id, 0xDEADU));
            assert(starstruck_task_find(&runtime.manager, killed_task_id)->state ==
                STARSTRUCK_TASK_ZOMBIE);
            assert(starstruck_x64_scheduler_get_exit_status(
                &scheduler, killed_task_id, &status));
            assert(status == 0xDEADU);
            /* Already ended: still 1, and the status stays. */
            assert(starstruck_x64_scheduler_kill_user_process(
                &scheduler, killed_task_id, 0xBEEFU));
            assert(starstruck_x64_scheduler_get_exit_status(
                &scheduler, killed_task_id, &status));
            assert(status == 0xDEADU);
            assert(starstruck_x64_user_process_reap(
                       &scheduler, &killed_process, killed_task_id,
                       reap_test_release, NULL, &status, &status_valid) ==
                STARSTRUCK_X64_USER_PROCESS_REAP_OK);
            assert(status_valid == 1 && status == 0xDEADU);
        }

        /* A paused program is never picked, even when ready. */
        {
            struct starstruck_x64_user_process paused_process = {0};
            uint64_t paused_task_id = STARSTRUCK_TASK_INVALID_ID;
            uint64_t status = 0U;
            int status_valid = 0;

            assert(starstruck_x64_user_process_prepare(
                &paused_process, &test_space,
                TEST_USER_CODE_ENTRY, TEST_USER_STACK_TOP, 0x202U));
            assert(starstruck_x64_user_process_schedule(
                &scheduler, &paused_process, &paused_task_id));
            assert(!starstruck_x64_scheduler_suspend_user_process(
                &scheduler, STARSTRUCK_TASK_INVALID_ID));
            assert(!starstruck_x64_scheduler_suspend_user_process(
                &scheduler, paused_task_id + 100U));
            assert(!starstruck_x64_scheduler_suspend_user_process(
                NULL, paused_task_id));
            assert(starstruck_x64_scheduler_suspend_user_process(
                &scheduler, paused_task_id));
            assert(starstruck_x64_scheduler_suspend_user_process(
                &scheduler, paused_task_id));
            /* Not run yet: no processor time. Unknown tasks have none to give. */
            {
                uint64_t ticks = 99U;
                assert(starstruck_x64_scheduler_cpu_ticks(
                    &scheduler, paused_task_id, &ticks) && ticks == 0U);
                assert(!starstruck_x64_scheduler_cpu_ticks(
                    &scheduler, paused_task_id + 100U, &ticks) && ticks == 0U);
                assert(!starstruck_x64_scheduler_cpu_ticks(
                    &scheduler, paused_task_id, NULL));
            }
            /* Ready but held back: run finds nothing to run. */
            assert(!starstruck_x64_scheduler_run(&scheduler));
            assert(starstruck_task_find(&runtime.manager, paused_task_id)->state ==
                STARSTRUCK_TASK_READY);
            assert(starstruck_x64_scheduler_resume_user_process(
                &scheduler, paused_task_id));

            /*
             * Processor-time budget: a share up to the window length; one
             * over its budget waits (never picked) until a new window.
             */
            {
                struct starstruck_x64_scheduler_task *budgeted = NULL;
                for (size_t i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i)
                    if (scheduler.tasks[i].occupied != 0U &&
                        scheduler.tasks[i].id == paused_task_id)
                        budgeted = &scheduler.tasks[i];
                assert(budgeted != NULL);
                assert(scheduler.cpu_window_length == STARSTRUCK_X64_CPU_WINDOW_TICKS);
                assert(!starstruck_x64_scheduler_set_cpu_share(
                    &scheduler, paused_task_id, STARSTRUCK_X64_CPU_WINDOW_TICKS + 1U));
                assert(!starstruck_x64_scheduler_set_cpu_share(
                    &scheduler, paused_task_id + 100U, 5U));
                assert(starstruck_x64_scheduler_set_cpu_share(
                    &scheduler, paused_task_id, 5U));
                assert(budgeted->cpu_share == 5U);
                /* As if the timer found it at its share. */
                budgeted->window_ticks = 5U;
                budgeted->throttled = 1U;
                assert(!starstruck_x64_scheduler_run(&scheduler));
                scheduler.cpu_window_start = 1000U;
                assert(starstruck_x64_scheduler_roll_cpu_window(&scheduler, 1099U) == 0);
                assert(budgeted->throttled == 1U);
                assert(starstruck_x64_scheduler_roll_cpu_window(&scheduler, 1100U) == 1);
                assert(budgeted->throttled == 0U && budgeted->window_ticks == 0U);
                assert(scheduler.cpu_window_start == 1100U);
                /* Nothing over budget: a new window releases nobody. */
                assert(starstruck_x64_scheduler_roll_cpu_window(&scheduler, 1300U) == 0);
                assert(starstruck_x64_scheduler_set_cpu_share(
                    &scheduler, paused_task_id, 0U));
                scheduler.cpu_window_start = 0U;
            }

            assert(starstruck_x64_scheduler_suspend_user_process(
                &scheduler, paused_task_id));
            /* A paused program can still be ended; then it cannot be paused. */
            assert(starstruck_x64_scheduler_kill_user_process(
                &scheduler, paused_task_id, 0x77U));
            assert(!starstruck_x64_scheduler_suspend_user_process(
                &scheduler, paused_task_id));
            assert(!starstruck_x64_scheduler_resume_user_process(
                &scheduler, paused_task_id));
            assert(starstruck_x64_user_process_reap(
                       &scheduler, &paused_process, paused_task_id,
                       reap_test_release, NULL, &status, &status_valid) ==
                STARSTRUCK_X64_USER_PROCESS_REAP_OK);
            assert(status_valid == 1 && status == 0x77U);
        }

        assert(starstruck_address_space_unmap_user_page(
            &test_space, TEST_USER_STACK_PAGE));
        assert(starstruck_address_space_unmap_user_page(
            &test_space, TEST_USER_CODE_PAGE));
        assert(pmm.free_pages == initial_free);
    }

    assert(test_space.reference_count == 1U);
    assert(starstruck_address_space_destroy(&test_space));
    assert(pmm.free_pages == free_before_space);
    assert(starstruck_pmm_validate(&pmm));
}

int main(void)
{
    initialize_runtime();
    starstruck_test_call_on_stack(
        (uint64_t)(uintptr_t)(bootstrap_stack + sizeof(bootstrap_stack)),
        run_scheduler_test,
        NULL);
    puts("cooperative scheduler tests passed.");
    return 0;
}
