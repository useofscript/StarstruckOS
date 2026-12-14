#include "task_manager.h"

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
