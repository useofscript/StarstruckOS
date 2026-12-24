#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "address_space.h"
#include "channel.h"
#include "handle_table.h"
#include "program_limits.h"
#include "program_spawn.h"
#include "scheduler.h"
#include "syscall.h"
#include "user_process.h"
#include "user_process_state.h"
#include "wraith_hooks.h"

#define TEST_USER_CODE (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x1000ULL)
#define TEST_USER_STACK (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x3000ULL)
#define TEST_USER_BUFFER (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x2000ULL)
/* A writable user region for results (channel_create pairs, received bytes). */
#define TEST_USER_OUT (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x5000ULL)
#define TEST_TASK_ID 17U
#define TEST_CR3 0x12345000ULL

static struct starstruck_address_space test_space;
static struct starstruck_x64_user_process test_process;
static struct starstruck_x64_scheduler test_scheduler;
static struct starstruck_x64_scheduler_task test_task;
static uint8_t test_user_bytes[STARSTRUCK_X64_SYSCALL_MAX_WRITE];
static char captured_bytes[STARSTRUCK_X64_SYSCALL_MAX_WRITE];
static size_t captured_length;
static unsigned int write_calls;
static unsigned int yield_calls;
static int yield_should_fail;
static int copy_should_fail;
static int write_should_fail;
static struct starstruck_handle_table test_handles;
static int process_has_handles;
static unsigned int retain_calls;
static unsigned int release_calls;
static uint32_t last_kind;
static uint32_t last_object;
static int retain_should_fail;
static int object_context_tag;
static uint8_t test_out_bytes[128];
static int copy_out_should_fail;
static unsigned int copy_out_calls;
static struct starstruck_channel_pool test_channels;

/* The spawner itself is tested in program_spawn_test; here only the call. */
static unsigned spawn_calls;
static int32_t spawn_result;
static struct starstruck_handle_table *spawn_table;
static uint64_t spawn_args[4];
static int spawner_tag;
#define TEST_SPAWNER ((struct starstruck_x64_spawner *)(void *)&spawner_tag)
#define TEST_PROCESS_OBJECT 0x101U
static struct starstruck_x64_kernel_objects test_objects;
static struct starstruck_x64_kernel_objects other_objects;
static unsigned object_retains, object_releases, wait_calls;
static unsigned watch_calls, block_calls, wake_calls, kill_calls;
static int32_t kill_result;
#define TEST_CHILD_TASK 0x77U
static int watch_should_fail, block_should_fail;
static uint64_t watched_task, woken_task;
/* What "happens elsewhere" while the caller sleeps. */
static void (*block_hook)(void);
static uint32_t last_process_object;
static int32_t wait_result;
static uint64_t wait_status;

int starstruck_x64_spawn_object_retain(
    struct starstruck_x64_spawner *spawner, uint32_t object)
{
    assert(spawner == TEST_SPAWNER);
    ++object_retains;
    last_process_object = object;
    return object == TEST_PROCESS_OBJECT;
}

void starstruck_x64_spawn_object_release(
    struct starstruck_x64_spawner *spawner, uint32_t object)
{
    assert(spawner == TEST_SPAWNER);
    ++object_releases;
    last_process_object = object;
}

int32_t starstruck_x64_spawn_object_wait(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *status_out)
{
    assert(spawner == TEST_SPAWNER && object == TEST_PROCESS_OBJECT);
    ++wait_calls;
    *status_out = wait_status;
    return wait_result;
}

int32_t starstruck_x64_spawn_object_kill(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *task_id_out)
{
    assert(spawner == TEST_SPAWNER && object == TEST_PROCESS_OBJECT);
    ++kill_calls;
    *task_id_out = kill_result == 0 ? TEST_CHILD_TASK : 0U;
    return kill_result;
}

/* WRAITH's process control: which task the spawner knows, and what was done. */
static uint64_t live_spawned_task;
static unsigned suspend_calls, resume_calls, direct_kill_calls;
static int control_should_fail;
static uint64_t controlled_task, direct_kill_status;

/* memory_grow: the heap the program has, what the kernel adds, root pairing. */
static uint32_t heap_now;
static uint64_t grow_answer;
static uint32_t grow_asked;
static unsigned root_enters, root_leaves;
static int root_should_fail;

uint32_t starstruck_address_space_heap_pages(
    const struct starstruck_address_space *space)
{
    assert(space == &test_space);
    return heap_now;
}

uint64_t starstruck_address_space_grow_heap(
    struct starstruck_address_space *space, uint32_t page_count)
{
    assert(space == &test_space && root_enters == root_leaves + 1U);
    grow_asked = page_count;
    if (grow_answer != 0U)
        heap_now += page_count;
    return grow_answer;
}

int starstruck_x64_scheduler_enter_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    assert(scheduler == &test_scheduler && section != NULL);
    if (root_should_fail)
        return 0;
    ++root_enters;
    section->active = 1U;
    return 1;
}

void starstruck_x64_scheduler_leave_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    assert(scheduler == &test_scheduler && section->active == 1U);
    ++root_leaves;
}

/* Children the calling program has running, for its limit of 2. */
static uint32_t children_now;

/* Limits: the caller's (when set), and what spawn gave the child. */
static int caller_has_limits;
static struct starstruck_program_limits caller_limits;
static uint64_t limits_set_task;
static struct starstruck_program_limits limits_set;
static uint64_t share_set_task;
static uint32_t share_set;

int starstruck_x64_spawn_limits_of(
    const struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    struct starstruck_program_limits *limits_out)
{
    assert(spawner == TEST_SPAWNER && limits_out != NULL);
    if (!caller_has_limits || task_id != TEST_TASK_ID)
        return 0;
    *limits_out = caller_limits;
    return 1;
}

int starstruck_x64_spawn_set_limits(
    struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    const struct starstruck_program_limits *limits)
{
    assert(spawner == TEST_SPAWNER && limits != NULL);
    limits_set_task = task_id;
    limits_set = *limits;
    return 1;
}

int starstruck_x64_scheduler_set_cpu_share(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id, uint32_t share)
{
    assert(scheduler == &test_scheduler);
    share_set_task = task_id;
    share_set = share;
    return 1;
}

uint32_t starstruck_x64_spawn_children_of(
    const struct starstruck_x64_spawner *spawner, uint64_t parent_task_id)
{
    assert(spawner == TEST_SPAWNER && parent_task_id == TEST_TASK_ID);
    return children_now;
}

int starstruck_x64_spawn_has_live_task(
    const struct starstruck_x64_spawner *spawner, uint64_t task_id)
{
    assert(spawner == TEST_SPAWNER);
    return task_id != 0U && task_id == live_spawned_task;
}

int starstruck_x64_scheduler_suspend_user_process(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id)
{
    assert(scheduler == &test_scheduler);
    ++suspend_calls;
    controlled_task = task_id;
    return !control_should_fail;
}

int starstruck_x64_scheduler_resume_user_process(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id)
{
    assert(scheduler == &test_scheduler);
    ++resume_calls;
    controlled_task = task_id;
    return !control_should_fail;
}

int starstruck_x64_scheduler_kill_user_process(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id,
    uint64_t status)
{
    assert(scheduler == &test_scheduler);
    ++direct_kill_calls;
    controlled_task = task_id;
    direct_kill_status = status;
    return !control_should_fail;
}

int starstruck_x64_spawn_object_watch(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t task_id)
{
    assert(spawner == TEST_SPAWNER && object == TEST_PROCESS_OBJECT);
    ++watch_calls;
    watched_task = task_id;
    return !watch_should_fail;
}

int32_t starstruck_x64_spawn_from_user(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_address_space *user_space,
    struct starstruck_handle_table *parent_handles,
    uint64_t image,
    size_t image_size,
    uint64_t handles,
    size_t handle_count,
    uint64_t *task_id_out,
    uint32_t *process_object_out)
{
    assert(spawner == TEST_SPAWNER);
    assert(process_object_out != NULL);
    assert(user_space == starstruck_x64_user_process_address_space(&test_process));
    assert(task_id_out != NULL);
    ++spawn_calls;
    spawn_table = parent_handles;
    spawn_args[0] = image;
    spawn_args[1] = (uint64_t)image_size;
    spawn_args[2] = handles;
    spawn_args[3] = (uint64_t)handle_count;
    *task_id_out = 77U;
    *process_object_out = spawn_result == 0 ? TEST_PROCESS_OBJECT : 0U;
    return spawn_result;
}

struct starstruck_handle_table *starstruck_x64_user_process_handles(
    const struct starstruck_x64_user_process *process)
{
    assert(process == &test_process);
    return process_has_handles ? &test_handles : NULL;
}

static int count_retain(void *context, uint32_t kind, uint32_t object)
{
    assert(context == &object_context_tag);
    ++retain_calls;
    last_kind = kind;
    last_object = object;
    return !retain_should_fail;
}

static void count_release(void *context, uint32_t kind, uint32_t object)
{
    assert(context == &object_context_tag);
    ++release_calls;
    last_kind = kind;
    last_object = object;
}

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    return space == &test_space;
}

int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t address,
    size_t length,
    uint32_t access)
{
    if (space != &test_space || length == 0U)
        return 0;
    if (address == TEST_USER_CODE)
        return access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                          STARSTRUCK_VMM_USER_ACCESS_EXECUTE);
    if (address == TEST_USER_STACK - 1U)
        return access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                          STARSTRUCK_VMM_USER_ACCESS_WRITE);
    if (address >= TEST_USER_BUFFER &&
        address - TEST_USER_BUFFER <= sizeof(test_user_bytes) &&
        length <= sizeof(test_user_bytes) -
            (size_t)(address - TEST_USER_BUFFER))
        return access == STARSTRUCK_VMM_USER_ACCESS_READ;
    if (address >= TEST_USER_OUT &&
        address - TEST_USER_OUT <= sizeof(test_out_bytes) &&
        length <= sizeof(test_out_bytes) - (size_t)(address - TEST_USER_OUT))
        return access == STARSTRUCK_VMM_USER_ACCESS_WRITE;
    return 0;
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t destination,
    const void *source,
    size_t length)
{
    ++copy_out_calls;
    if (copy_out_should_fail || space != &test_space || source == NULL ||
        destination < TEST_USER_OUT ||
        destination - TEST_USER_OUT > sizeof(test_out_bytes) ||
        length > sizeof(test_out_bytes) - (size_t)(destination - TEST_USER_OUT))
        return 0;
    for (size_t i = 0U; i < length; ++i)
        test_out_bytes[destination - TEST_USER_OUT + i] = ((const uint8_t *)source)[i];
    return 1;
}

int starstruck_address_space_copy_from_user(
    struct starstruck_address_space *space,
    void *destination,
    uint64_t source,
    size_t length)
{
    if (copy_should_fail || space != &test_space ||
        destination == NULL || source != TEST_USER_BUFFER ||
        length > sizeof(test_user_bytes))
        return 0;
    for (size_t i = 0U; i < length; ++i)
        ((uint8_t *)destination)[i] = test_user_bytes[i];
    return 1;
}

int starstruck_x64_user_process_is_bound_to(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return process == &test_process &&
        scheduler == &test_scheduler && task_id == TEST_TASK_ID;
}

struct starstruck_address_space *starstruck_x64_user_process_address_space(
    const struct starstruck_x64_user_process *process)
{
    return process == &test_process ? &test_space : NULL;
}

int starstruck_x64_user_process_matches_snapshot(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_user_process *snapshot)
{
    return process == &test_process && snapshot == &test_task.user_process_snapshot;
}

int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process)
{
    return process == &test_process;
}

int starstruck_x64_scheduler_yield_current(
    struct starstruck_x64_scheduler *scheduler)
{
    ++yield_calls;
    return scheduler == &test_scheduler && !yield_should_fail;
}

int starstruck_x64_scheduler_block_current(
    struct starstruck_x64_scheduler *scheduler)
{
    ++block_calls;
    if (scheduler != &test_scheduler || block_should_fail)
        return 0;
    if (block_hook != NULL)
        block_hook();
    return 1;
}

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id)
{
    assert(scheduler == &test_scheduler);
    ++wake_calls;
    woken_task = task_id;
    return 1;
}

/*
 * Timed sleeps: the hook plays the other side while the caller sleeps; it
 * returns non-zero when it woke the sleeper. Otherwise the clock jumps to
 * the deadline.
 */
static volatile uint64_t fake_ticks;
static unsigned timed_block_calls;
static int (*timed_hook)(void);

int starstruck_x64_scheduler_block_current_until(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick, uint64_t deadline_tick)
{
    assert(scheduler == &test_scheduler && deadline_tick != 0U);
    ++timed_block_calls;
    if (deadline_tick <= now_tick)
        return STARSTRUCK_X64_SLEEP_DEADLINE;
    if (timed_hook != NULL && timed_hook())
        return STARSTRUCK_X64_SLEEP_WOKEN;
    fake_ticks = deadline_tick;
    return STARSTRUCK_X64_SLEEP_DEADLINE;
}

/* Sleeping in process_wait: the kernel reaps the child meanwhile. */
static void child_reaped_meanwhile(void)
{
    wait_result = 0;
}

void starstruck_x64_scheduler_exit_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t status)
{
    (void)scheduler;
    (void)status;
    __builtin_trap();
}

static int capture_write(void *context, const char *bytes, size_t length)
{
    assert(context == &captured_length);
    ++write_calls;
    captured_length = length;
    for (size_t i = 0U; i < length; ++i)
        captured_bytes[i] = bytes[i];
    return !write_should_fail;
}

static void reset_frame(struct starstruck_x64_interrupt_frame *frame)
{
    *frame = (struct starstruck_x64_interrupt_frame){0};
    frame->vector = STARSTRUCK_X64_SYSCALL_VECTOR;
    frame->code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;
    frame->instruction_pointer = TEST_USER_CODE;
    frame->rflags = 0x202U;
    frame->stack_pointer = TEST_USER_STACK;
    frame->stack_segment = STARSTRUCK_X64_USER_DATA_SELECTOR;
}

static void reset_fixture(void)
{
    test_space = (struct starstruck_address_space){0};
    test_space.vmm.root_physical_address = TEST_CR3;
    test_process = (struct starstruck_x64_user_process){0};
    starstruck_x64_user_process_state(&test_process)->address_space = &test_space;
    starstruck_x64_user_process_state(&test_process)->scheduler = &test_scheduler;
    starstruck_x64_user_process_state(&test_process)->scheduler_task_id = TEST_TASK_ID;
    starstruck_x64_user_process_state(&test_process)->task_bound = 1U;
    starstruck_x64_user_process_state(&test_process)->initialized = 1U;
    test_scheduler = (struct starstruck_x64_scheduler){0};
    test_task = (struct starstruck_x64_scheduler_task){0};
    test_task.id = TEST_TASK_ID;
    test_task.address_space = &test_space;
    test_task.user_process = &test_process;
    test_task.user_process_snapshot = test_process;
    test_scheduler.current = &test_task;
    test_scheduler.current_task_id = TEST_TASK_ID;
    test_scheduler.active_cr3 = TEST_CR3;
    test_scheduler.cr3_switching_enabled = 1U;
    test_scheduler.initialized = 1U;
    for (size_t i = 0U; i < sizeof(test_user_bytes); ++i)
        test_user_bytes[i] = (uint8_t)(i & 0xFFU);
    captured_length = 0U;
    write_calls = 0U;
    yield_calls = 0U;
    yield_should_fail = 0;
    copy_should_fail = 0;
    write_should_fail = 0;
    assert(starstruck_rust_handle_table_init(&test_handles) == STARSTRUCK_HANDLE_OK);
    process_has_handles = 1;
    retain_calls = 0U;
    release_calls = 0U;
    last_kind = 0U;
    last_object = 0U;
    retain_should_fail = 0;
    for (size_t i = 0U; i < sizeof(test_out_bytes); ++i)
        test_out_bytes[i] = 0xEEU;
    copy_out_should_fail = 0;
    copy_out_calls = 0U;
    assert(starstruck_rust_channel_pool_init(&test_channels) == STARSTRUCK_CHANNEL_OK);
    test_objects.channels = &test_channels;
    test_objects.spawner = TEST_SPAWNER;
    other_objects.channels = NULL;
    other_objects.spawner = NULL;
    object_retains = object_releases = wait_calls = 0U;
    watch_calls = block_calls = wake_calls = kill_calls = 0U;
    kill_result = 0;
    watch_should_fail = block_should_fail = 0;
    watched_task = woken_task = 0U;
    block_hook = NULL;
    test_objects.scheduler = NULL;
    test_objects.ticks = NULL;
    memset(&test_objects.wraith, 0, sizeof(test_objects.wraith));
    fake_ticks = 1000U;
    timed_block_calls = 0U;
    timed_hook = NULL;
    children_now = 0U;
    heap_now = 0U;
    grow_answer = 0U;
    grow_asked = 0U;
    root_enters = root_leaves = 0U;
    root_should_fail = 0;
    memset(test_objects.channel_waiters, 0, sizeof(test_objects.channel_waiters));
    last_process_object = 0U;
    wait_result = 0;
    wait_status = 0U;
}

static int64_t dispatch_write(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame,
    uint64_t descriptor,
    uint64_t buffer,
    uint64_t length)
{
    reset_frame(frame);
    frame->rax = STARSTRUCK_X64_SYSCALL_WRITE;
    frame->rdi = descriptor;
    frame->rsi = buffer;
    frame->rdx = length;
    assert(starstruck_x64_syscall_dispatch(context, frame));
    return (int64_t)frame->rax;
}

static void test_successful_stdout_and_stderr(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();

    assert(dispatch_write(&context, &frame, 1U, TEST_USER_BUFFER, 8U) == 8);
    assert(write_calls == 1U && captured_length == 8U);
    for (size_t i = 0U; i < captured_length; ++i)
        assert((uint8_t)captured_bytes[i] == test_user_bytes[i]);

    assert(dispatch_write(&context, &frame, 2U, TEST_USER_BUFFER, 4U) == 4);
    assert(write_calls == 2U && captured_length == 4U);
}

static void test_rejects_invalid_descriptor_and_length(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();

    assert(dispatch_write(&context, &frame, 3U, TEST_USER_BUFFER, 1U) == -9);
    assert(write_calls == 0U);
    assert(dispatch_write(&context, &frame, 1U, TEST_USER_BUFFER,
        STARSTRUCK_X64_SYSCALL_MAX_WRITE + 1U) == -22);
    assert(write_calls == 0U);
}

static void test_rejects_bad_user_memory_and_copy_failure(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();

    assert(dispatch_write(&context, &frame, 1U,
        STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U, 1U) == -14);
    assert(write_calls == 0U);

    copy_should_fail = 1;
    assert(dispatch_write(&context, &frame, 1U, TEST_USER_BUFFER, 1U) == -14);
    assert(write_calls == 0U);
}

static void test_reports_output_failure_and_zero_length(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();

    write_should_fail = 1;
    assert(dispatch_write(&context, &frame, 1U, TEST_USER_BUFFER, 1U) == -5);
    assert(write_calls == 1U);

    context.write = NULL;
    assert(dispatch_write(&context, &frame, 1U, TEST_USER_BUFFER, 0U) == 0);
    assert(write_calls == 1U);
}

static void test_rejects_kernel_origin_frame_without_mutation(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();
    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_WRITE;
    frame.rdi = 1U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = 1U;
    frame.code_segment = 0x08U;
    assert(!starstruck_x64_syscall_dispatch(&context, &frame));
    assert(frame.rax == STARSTRUCK_X64_SYSCALL_WRITE);
    assert(write_calls == 0U);
}

static void test_yield_success_and_scheduler_failure(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();

    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_YIELD;
    assert(starstruck_x64_syscall_dispatch(&context, &frame));
    assert(frame.rax == 0U);
    assert(yield_calls == 1U);

    yield_should_fail = 1;
    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_YIELD;
    assert(starstruck_x64_syscall_dispatch(&context, &frame));
    assert((int64_t)frame.rax == -22);
    assert(yield_calls == 2U);
}

static void test_unknown_syscall_returns_enosys(void)
{
    struct starstruck_x64_syscall_context context = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();
    reset_frame(&frame);
    frame.rax = UINT64_MAX;
    assert(starstruck_x64_syscall_dispatch(&context, &frame));
    assert((int64_t)frame.rax == -38);
    assert(write_calls == 0U);
}

#define TEST_KIND 3U
#define TEST_OBJECT 40U
#define TEST_READ 1U
#define TEST_WRITE 2U
#define TEST_GRANT 4U

static struct starstruck_x64_syscall_context handle_context(void)
{
    return (struct starstruck_x64_syscall_context){
        &test_scheduler, capture_write, &captured_length,
        count_retain, count_release, &object_context_tag, NULL, NULL
    };
}

static int64_t dispatch_handle_call(
    struct starstruck_x64_syscall_context *context,
    uint64_t number,
    uint64_t first,
    uint64_t second)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_frame(&frame);
    frame.rax = number;
    frame.rdi = first;
    frame.rsi = second;
    assert(starstruck_x64_syscall_dispatch(context, &frame));
    return (int64_t)frame.rax;
}

static uint32_t insert_test_handle(uint32_t rights)
{
    uint32_t handle = 0U;
    assert(starstruck_rust_handle_insert(&test_handles, TEST_KIND, rights,
        TEST_OBJECT, &handle) == STARSTRUCK_HANDLE_OK);
    return handle;
}

static void test_duplicate_then_close_moves_references(void)
{
    struct starstruck_x64_syscall_context context = handle_context();
    uint32_t kind = 0U, rights = 0U, object = 0U;
    uint32_t source;
    int64_t copy;
    reset_fixture();
    source = insert_test_handle(TEST_READ | TEST_WRITE);

    copy = dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ);
    assert(copy > 0 && copy <= (int64_t)UINT32_MAX && (uint32_t)copy != source);
    assert(retain_calls == 1U && release_calls == 0U);
    assert(last_kind == TEST_KIND && last_object == TEST_OBJECT);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 2);
    assert(starstruck_rust_handle_describe(&test_handles, (uint32_t)copy,
        &kind, &rights, &object) == STARSTRUCK_HANDLE_OK);
    assert(kind == TEST_KIND && rights == TEST_READ && object == TEST_OBJECT);

    /* A copy with fewer rights can never give them back. */
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        (uint64_t)copy, TEST_READ | TEST_WRITE) == -13);
    assert(retain_calls == 1U);

    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        (uint64_t)copy, 0U) == 0);
    assert(release_calls == 1U);
    assert(last_kind == TEST_KIND && last_object == TEST_OBJECT);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 1);

    /* The old number is dead and closing it again releases nothing. */
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        (uint64_t)copy, 0U) == -9);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        (uint64_t)copy, TEST_READ) == -9);
    assert(retain_calls == 1U && release_calls == 1U);

    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        source, 0U) == 0);
    assert(release_calls == 2U);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 0);
    assert(write_calls == 0U && yield_calls == 0U);
}

static void test_handle_arguments_are_checked_first(void)
{
    struct starstruck_x64_syscall_context context = handle_context();
    uint32_t source;
    reset_fixture();
    source = insert_test_handle(TEST_READ);

    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE, 0U, 0U) == -9);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        (1ULL << 32) | source, 0U) == -9);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, 0U) == -22);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, 0x100U | TEST_READ) == -22);
    /* A bad handle is reported before bad rights. */
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        0U, 0U) == -9);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_GRANT) == -13);
    assert(retain_calls == 0U && release_calls == 0U);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 1);
}

static void test_handle_calls_need_object_ops_and_a_table(void)
{
    struct starstruck_x64_syscall_context bare = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL, NULL, NULL
    };
    struct starstruck_x64_syscall_context half = handle_context();
    struct starstruck_x64_syscall_context context = handle_context();
    uint32_t source;
    reset_fixture();
    source = insert_test_handle(TEST_READ);
    half.retain_object = NULL;

    assert(dispatch_handle_call(&bare, STARSTRUCK_X64_SYSCALL_CLOSE, source, 0U) == -38);
    assert(dispatch_handle_call(&bare, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ) == -38);
    assert(dispatch_handle_call(&half, STARSTRUCK_X64_SYSCALL_CLOSE, source, 0U) == -38);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 1);

    process_has_handles = 0;
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE, source, 0U) == -9);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ) == -9);
    assert(retain_calls == 0U && release_calls == 0U);
}

static void test_duplicate_failures_leave_no_reference_behind(void)
{
    struct starstruck_x64_syscall_context context = handle_context();
    uint32_t source;
    uint32_t filler = 0U;
    reset_fixture();
    source = insert_test_handle(TEST_READ);

    retain_should_fail = 1;
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ) == -12);
    assert(retain_calls == 1U && release_calls == 0U);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 1);
    retain_should_fail = 0;

    while (starstruck_rust_handle_table_validate(&test_handles) <
           (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS)
        assert(starstruck_rust_handle_insert(&test_handles, TEST_KIND,
            TEST_READ, TEST_OBJECT, &filler) == STARSTRUCK_HANDLE_OK);
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ) == -24);
    assert(retain_calls == 1U && release_calls == 0U);

    /* A damaged table is refused before any reference is taken. */
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        filler, 0U) == 0);
    assert(release_calls == 1U);
    test_handles.reserved = 1U;
    assert(dispatch_handle_call(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        source, TEST_READ) == -22);
    assert(retain_calls == 1U && release_calls == 1U);
}

static struct starstruck_x64_syscall_context channel_context(void)
{
    return (struct starstruck_x64_syscall_context){
        &test_scheduler, capture_write, &captured_length,
        starstruck_x64_kernel_object_retain, starstruck_x64_kernel_object_release,
        &test_objects, &test_channels, TEST_SPAWNER
    };
}

static int64_t dispatch_three(
    struct starstruck_x64_syscall_context *context,
    uint64_t number,
    uint64_t first,
    uint64_t second,
    uint64_t third)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_frame(&frame);
    frame.rax = number;
    frame.rdi = first;
    frame.rsi = second;
    frame.rdx = third;
    assert(starstruck_x64_syscall_dispatch(context, &frame));
    return (int64_t)frame.rax;
}

static uint32_t out_word(size_t index)
{
    uint32_t value = 0U;
    for (size_t i = 0U; i < 4U; ++i)
        value |= (uint32_t)test_out_bytes[index * 4U + i] << (8U * i);
    return value;
}

/* Make a channel; returns its two handles through the writable region. */
static void create_channel(
    struct starstruck_x64_syscall_context *context,
    uint32_t *first,
    uint32_t *second)
{
    assert(dispatch_three(context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == 0);
    *first = out_word(0U);
    *second = out_word(1U);
    assert(*first != 0U && *second != 0U && *first != *second);
}

static void test_channel_round_trip(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    uint32_t kind = 0U, rights = 0U, object = 0U;
    uint32_t a, b;
    reset_fixture();

    create_channel(&context, &a, &b);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 2);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 1);
    assert(starstruck_rust_handle_describe(&test_handles, a, &kind, &rights,
        &object) == STARSTRUCK_HANDLE_OK);
    assert(kind == STARSTRUCK_X64_OBJECT_KIND_CHANNEL &&
        rights == STARSTRUCK_X64_CHANNEL_RIGHTS);

    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        a, TEST_USER_BUFFER, 5U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == 5);
    for (size_t i = 0U; i < 5U; ++i)
        assert(test_out_bytes[8U + i] == test_user_bytes[i]);
    assert(test_out_bytes[13U] == 0xEEU);
    /* Messages go one way only: A's own inbox is still empty. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        a, TEST_USER_OUT + 8U, 64U) == -11);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == -11);

    /* An empty message needs no buffer at either end. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        b, 0U, 0U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        a, 0U, 0U) == 0);

    /* Closing A drops its reference; B then sees the other end gone. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, a, 0U, 0U) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 1);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == -32);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        b, TEST_USER_BUFFER, 1U) == -32);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, b, 0U, 0U) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 0);
}

static void test_channel_rights_kinds_and_arguments(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    uint32_t a, b, other;
    int64_t send_only;
    reset_fixture();
    create_channel(&context, &a, &b);

    /* A duplicate keeps the channel alive and can lose a right. */
    send_only = dispatch_three(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        a, STARSTRUCK_X64_CHANNEL_RIGHT_SEND, 0U);
    assert(send_only > 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        (uint64_t)send_only, TEST_USER_OUT, 64U) == -13);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, a, 0U, 0U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, TEST_USER_BUFFER, 3U) == 0);

    /* Bad arguments, in order: handle, then size, then the buffer. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        0U, 0U, 1000U) == -9);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, TEST_USER_BUFFER, 65U) == -90);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U, 1U) == -14);
    copy_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, TEST_USER_BUFFER, 1U) == -14);
    copy_should_fail = 0;

    /* A handle to something that is not a channel is refused. */
    other = insert_test_handle(TEST_READ | TEST_WRITE);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        other, TEST_USER_BUFFER, 1U) == -22);

    /* A bad or too-small buffer keeps the message queued. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_BUFFER, 64U) == -14);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT, 2U) == -90);
    assert(copy_out_calls == 1U);
    /* A huge capacity is capped at 64 bytes, which fit. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 64U, UINT64_MAX) == 3);
    for (size_t i = 0U; i < 3U; ++i)
        assert(test_out_bytes[64U + i] == test_user_bytes[i]);

    /* A full inbox pushes back. */
    for (unsigned int i = 0U; i < STARSTRUCK_CHANNEL_QUEUE_DEPTH; ++i)
        assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
            (uint64_t)send_only, TEST_USER_BUFFER, 1U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, TEST_USER_BUFFER, 1U) == -11);

    /* Closing B wipes the four waiting messages; the copy then gets EPIPE. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, b, 0U, 0U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        (uint64_t)send_only, TEST_USER_BUFFER, 1U) == -32);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        (uint64_t)send_only, 0U, 0U) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
}

static void test_channel_create_failures_leave_nothing_behind(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    struct starstruck_x64_syscall_context mismatched = channel_context();
    struct starstruck_x64_syscall_context bare = {
        &test_scheduler, capture_write, &captured_length, NULL, NULL, NULL,
        &test_channels, NULL
    };
    uint32_t filler = 0U, a, b;
    reset_fixture();
    mismatched.object_context = &other_objects;

    assert(dispatch_three(&bare, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -38);
    assert(dispatch_three(&mismatched, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        1U, 0U, 0U) == -38);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U, 0U, 0U) == -14);
    /* Readable but not writable. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_BUFFER, 0U, 0U) == -14);
    copy_out_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -14);
    copy_out_should_fail = 0;
    assert(starstruck_rust_handle_table_validate(&test_handles) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);

    process_has_handles = 0;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -24);
    process_has_handles = 1;

    /* Room for one more handle is not room for a channel. */
    while (starstruck_rust_handle_table_validate(&test_handles) <
           (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS - 1)
        assert(starstruck_rust_handle_insert(&test_handles, TEST_KIND,
            TEST_READ, TEST_OBJECT, &filler) == STARSTRUCK_HANDLE_OK);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -24);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);

    /*
     * When the pool is full, create says so and adds no handle. Other
     * programs hold 5 channels, this one 3 (6 ends, under its limit of 8).
     */
    assert(starstruck_rust_handle_table_init(&test_handles) == STARSTRUCK_HANDLE_OK);
    for (unsigned int i = 0U; i < STARSTRUCK_CHANNEL_SLOTS - 3U; ++i) {
        uint32_t first = 0U, second = 0U;
        assert(starstruck_rust_channel_create(&test_channels, &first, &second) ==
            STARSTRUCK_CHANNEL_OK);
    }
    for (unsigned int i = 0U; i < 3U; ++i)
        create_channel(&context, &a, &b);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -23);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 6);
}

static struct starstruck_handle_table test_peer_handles;

static void test_connect_puts_one_end_in_each_table(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    uint32_t mine = 0U, theirs = 0U, kind = 0U, rights = 0U, object = 0U;
    uint8_t message[64];
    uint32_t length = 0U;
    reset_fixture();
    assert(starstruck_rust_handle_table_init(&test_peer_handles) ==
        STARSTRUCK_HANDLE_OK);

    assert(starstruck_x64_channel_connect(&test_channels, &test_handles,
        &test_peer_handles, &mine, &theirs) == 0);
    /* Fresh tables: each program finds its end at the first handle. */
    assert(mine == STARSTRUCK_HANDLE_FIRST && theirs == STARSTRUCK_HANDLE_FIRST);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 1);
    assert(starstruck_rust_handle_table_validate(&test_peer_handles) == 1);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 1);
    assert(starstruck_rust_handle_describe(&test_peer_handles, theirs, &kind,
        &rights, &object) == STARSTRUCK_HANDLE_OK);
    assert(kind == STARSTRUCK_X64_OBJECT_KIND_CHANNEL &&
        rights == STARSTRUCK_X64_CHANNEL_RIGHTS);

    /* This program sends with a system call; the peer's end receives it. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        mine, TEST_USER_BUFFER, 3U) == 0);
    assert(starstruck_rust_channel_receive(&test_channels, object, message,
        sizeof(message), &length) == STARSTRUCK_CHANNEL_OK);
    assert(length == 3U && message[0] == test_user_bytes[0] &&
        message[2] == test_user_bytes[2]);

    /* Closing the peer's end lets this program see it went away. */
    assert(starstruck_rust_handle_close(&test_peer_handles, theirs, &kind,
        &object) == STARSTRUCK_HANDLE_OK);
    starstruck_x64_kernel_object_release(&test_objects, kind, object);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        mine, TEST_USER_OUT, 64U) == -32);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, mine, 0U, 0U) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
}

static void test_connect_is_all_or_nothing(void)
{
    uint32_t first = 7U, second = 7U, filler = 0U;
    reset_fixture();
    assert(starstruck_rust_handle_table_init(&test_peer_handles) ==
        STARSTRUCK_HANDLE_OK);

    assert(starstruck_x64_channel_connect(NULL, &test_handles,
        &test_peer_handles, &first, &second) == -22);
    assert(first == 0U && second == 0U);
    assert(starstruck_x64_channel_connect(&test_channels, NULL,
        &test_peer_handles, &first, &second) == -22);
    assert(starstruck_x64_channel_connect(&test_channels, &test_handles,
        &test_peer_handles, NULL, &second) == -22);

    /* The second table is full: the first keeps no handle, the pool no channel. */
    while (starstruck_rust_handle_table_validate(&test_peer_handles) <
           (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS)
        assert(starstruck_rust_handle_insert(&test_peer_handles, TEST_KIND,
            TEST_READ, TEST_OBJECT, &filler) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_x64_channel_connect(&test_channels, &test_handles,
        &test_peer_handles, &first, &second) == -24);
    assert(first == 0U && second == 0U);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);

    /* The same table may hold both ends. */
    assert(starstruck_x64_channel_connect(&test_channels, &test_handles,
        &test_handles, &first, &second) == 0);
    assert(first != second);
    assert(starstruck_rust_handle_table_validate(&test_handles) == 2);
}

static int64_t dispatch_spawn_limited(
    struct starstruck_x64_syscall_context *context,
    uint64_t image, uint64_t size, uint64_t handles, uint64_t count,
    uint64_t limits)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_SPAWN;
    frame.rdi = image;
    frame.rsi = size;
    frame.rdx = handles;
    frame.r10 = count;
    frame.r8 = limits;
    assert(starstruck_x64_syscall_dispatch(context, &frame));
    return (int64_t)frame.rax;
}

static int64_t dispatch_spawn(struct starstruck_x64_syscall_context *context,
    uint64_t image, uint64_t size, uint64_t handles, uint64_t count)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_SPAWN;
    frame.rdi = image;
    frame.rsi = size;
    frame.rdx = handles;
    frame.r10 = count;
    assert(starstruck_x64_syscall_dispatch(context, &frame));
    return (int64_t)frame.rax;
}

static void test_spawn_checks_arguments_then_calls_the_spawner(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    struct starstruck_x64_syscall_context none = channel_context();
    uint32_t kind = 0U, rights = 0U, object = 0U;
    int64_t handle;
    reset_fixture();
    spawn_calls = 0U;
    spawn_result = 0;
    none.spawner = NULL;

    assert(dispatch_spawn(&none, TEST_USER_BUFFER, 64U, 0U, 0U) == -38);
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 0U, 0U, 0U) == -22);
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U * 1024U + 1U, 0U, 0U) == -7);
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, TEST_USER_OUT, 9U) == -22);
    assert(dispatch_spawn(&context, 0x1000U, 64U, 0U, 0U) == -14);
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0x1000U, 1U) == -14);
    /* The process handle needs a table to go into. */
    process_has_handles = 0;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -24);
    process_has_handles = 1;
    assert(spawn_calls == 0U);

    /* Success returns a process handle that can wait on the child. */
    handle = dispatch_spawn(&context, TEST_USER_BUFFER, 200U, TEST_USER_OUT, 2U);
    assert(handle > 0 && spawn_calls == 1U && spawn_table == &test_handles);
    assert(spawn_args[0] == TEST_USER_BUFFER && spawn_args[1] == 200U &&
        spawn_args[2] == TEST_USER_OUT && spawn_args[3] == 2U);
    assert(starstruck_rust_handle_describe(&test_handles, (uint32_t)handle,
        &kind, &rights, &object) == STARSTRUCK_HANDLE_OK);
    assert(kind == STARSTRUCK_X64_OBJECT_KIND_PROCESS &&
        rights == STARSTRUCK_X64_PROCESS_RIGHTS && object == TEST_PROCESS_OBJECT);
    /* Closing it drops the reference in the spawner. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE,
        (uint64_t)handle, 0U, 0U) == 0);
    assert(object_releases == 1U && last_process_object == TEST_PROCESS_OBJECT);

    /* A full table is refused before anything starts. */
    {
        uint32_t filler = 0U;
        while (starstruck_rust_handle_table_validate(&test_handles) <
               (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS)
            assert(starstruck_rust_handle_insert(&test_handles, TEST_KIND,
                TEST_READ, TEST_OBJECT, &filler) == STARSTRUCK_HANDLE_OK);
        assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -24);
        assert(spawn_calls == 1U);
        assert(starstruck_rust_handle_table_init(&test_handles) ==
            STARSTRUCK_HANDLE_OK);
    }
    /* Errors come back as they are. */
    spawn_result = -12;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -12);
}

static void put_user_limits(struct starstruck_program_limits limits)
{
    for (size_t i = 0U; i < sizeof(limits); ++i)
        test_user_bytes[i] = ((const uint8_t *)&limits)[i];
}

static void test_spawn_passes_limits_never_more_than_the_parent(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    const struct starstruck_program_limits defaults =
        starstruck_rust_program_limits_default();
    struct starstruck_program_limits asked = { 4U, 0U, 2U, 10U };
    reset_fixture();
    spawn_calls = 0U;
    spawn_result = 0;
    caller_has_limits = 0;
    limits_set_task = share_set_task = 0U;

    /* No limits given: the child gets the defaults and no budget. */
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(limits_set_task == 77U && share_set_task == 77U && share_set == 0U);
    assert(limits_set.heap_pages == defaults.heap_pages &&
        limits_set.children == defaults.children &&
        limits_set.channel_ends == defaults.channel_ends &&
        limits_set.cpu_share == 0U);

    /* Smaller limits are passed on, with the processor-time share. */
    put_user_limits(asked);
    assert(dispatch_spawn_limited(&context, TEST_USER_BUFFER, 64U, 0U, 0U,
        TEST_USER_BUFFER) > 0);
    assert(spawn_calls == 2U && limits_set.heap_pages == 4U &&
        limits_set.children == 0U && limits_set.channel_ends == 2U &&
        limits_set.cpu_share == 10U && share_set == 10U);

    /* More than the parent has, or than the kernel supports: refused first. */
    asked.children = defaults.children + 1U;
    put_user_limits(asked);
    assert(dispatch_spawn_limited(&context, TEST_USER_BUFFER, 64U, 0U, 0U,
        TEST_USER_BUFFER) == -1);
    asked.children = 0U;
    asked.heap_pages = STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES + 1U;
    put_user_limits(asked);
    assert(dispatch_spawn_limited(&context, TEST_USER_BUFFER, 64U, 0U, 0U,
        TEST_USER_BUFFER) == -22);
    assert(dispatch_spawn_limited(&context, TEST_USER_BUFFER, 64U, 0U, 0U,
        0x1000U) == -14);
    assert(spawn_calls == 2U);

    /* A child with its own limits: 0 children, 4 pages, a budget of 10. */
    caller_has_limits = 1;
    caller_limits = (struct starstruck_program_limits){ 4U, 0U, 2U, 10U };
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -11);
    caller_limits.children = 1U;
    /* Its child inherits its limits and its share by default... */
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(limits_set.heap_pages == 4U && limits_set.children == 1U &&
        limits_set.channel_ends == 2U && share_set == 10U);
    /* ...and can never be given no budget, or a bigger one. */
    asked = (struct starstruck_program_limits){ 4U, 0U, 2U, 0U };
    put_user_limits(asked);
    assert(dispatch_spawn_limited(&context, TEST_USER_BUFFER, 64U, 0U, 0U,
        TEST_USER_BUFFER) == -1);
    assert(spawn_calls == 3U);
    /* Its memory_grow stops at 4 pages, not 64. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_MEMORY_GROW,
        5U, 0U, 0U) == -12);
    caller_has_limits = 0;
}

static void test_process_wait_returns_the_childs_status(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    struct starstruck_x64_syscall_context none = channel_context();
    uint32_t channel_a = 0U, channel_b = 0U;
    uint64_t status = 0U;
    int64_t handle;
    reset_fixture();
    spawn_result = 0;
    none.spawner = NULL;

    handle = dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U);
    assert(handle > 0);
    assert(dispatch_three(&none, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == -38);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        0U, TEST_USER_OUT, 0U) == -9);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, 0x1000U, 0U) == -14);
    /* Readable but not writable: refused before the child is touched. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_BUFFER, 0U) == -14);
    assert(wait_calls == 0U);
    /* A channel handle is not a process. */
    create_channel(&context, &channel_a, &channel_b);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        channel_a, TEST_USER_OUT, 0U) == -22);

    /* While the child runs, the caller sleeps until it is reaped. */
    memset(test_out_bytes, 0xEE, sizeof(test_out_bytes));
    block_hook = child_reaped_meanwhile;
    wait_result = -11;
    wait_status = 0x52U;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == 0);
    memcpy(&status, test_out_bytes, sizeof(status));
    assert(status == 0x52U && wait_calls == 2U);
    assert(watch_calls == 1U && block_calls == 1U);
    assert(watched_task == test_scheduler.current_task_id);
    /* If it cannot sleep, -EAGAIN comes back and nothing is written. */
    memset(test_out_bytes, 0xEE, sizeof(test_out_bytes));
    wait_result = -11;
    watch_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == -11);
    assert(block_calls == 1U);
    watch_should_fail = 0;
    block_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == -11);
    assert(block_calls == 2U);
    assert(out_word(0U) == 0xEEEEEEEEU);
    block_should_fail = 0;
    wait_result = 0;
    wait_calls = 0U;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == 0);
    memcpy(&status, test_out_bytes, sizeof(status));
    assert(status == 0x52U && wait_calls == 1U);
    /* A failing copy of the status is reported. */
    copy_out_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_WAIT,
        (uint64_t)handle, TEST_USER_OUT, 0U) == -14);
    copy_out_should_fail = 0;
}

/* The other program's actions while the receiver sleeps. */
static struct starstruck_x64_syscall_context sleep_context;
static uint32_t sleep_sender;

static void other_program_sends(void)
{
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        sleep_sender, TEST_USER_BUFFER, 3U) == 0);
}

static void other_program_closes(void)
{
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CLOSE,
        sleep_sender, 0U, 0U) == 0);
}

static int64_t dispatch_receive_flags(uint32_t handle, uint64_t flags)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_frame(&frame);
    frame.rax = STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE;
    frame.rdi = handle;
    frame.rsi = TEST_USER_OUT + 8U;
    frame.rdx = 64U;
    frame.r10 = flags;
    assert(starstruck_x64_syscall_dispatch(&sleep_context, &frame));
    return (int64_t)frame.rax;
}

static void test_channel_receive_sleeps_until_a_message(void)
{
    uint32_t a = 0U, b = 0U;
    reset_fixture();
    sleep_context = channel_context();
    create_channel(&sleep_context, &a, &b);
    sleep_sender = a;

    /* With no scheduler to wake it, receive does not sleep. */
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == -11);
    assert(block_calls == 0U);

    /* A send from the other end wakes the sleeping receiver. */
    test_objects.scheduler = &test_scheduler;
    block_hook = other_program_sends;
    memset(test_out_bytes, 0xEE, sizeof(test_out_bytes));
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == 3);
    assert(block_calls == 1U && wake_calls == 1U);
    assert(woken_task == TEST_TASK_ID);
    for (size_t i = 0U; i < 3U; ++i)
        assert(test_out_bytes[8U + i] == test_user_bytes[i]);
    /* The wake used up the waiter: a later send wakes nobody. */
    block_hook = NULL;
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        a, TEST_USER_BUFFER, 1U) == 0);
    assert(wake_calls == 1U);
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == 1);
    assert(block_calls == 1U);

    /* If it cannot sleep, -EAGAIN; the waiter is taken back. */
    block_should_fail = 1;
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == -11);
    block_should_fail = 0;
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_SEND,
        a, TEST_USER_BUFFER, 1U) == 0);
    assert(wake_calls == 1U);
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == 1);

    /* NO_WAIT never sleeps; unknown flags are refused before anything else. */
    block_hook = other_program_sends;
    assert(dispatch_receive_flags(b, 1U) == -11);
    assert(dispatch_receive_flags(b, 2U) == -22);
    assert(dispatch_receive_flags(b, 3U) == -22);
    assert(block_calls == 2U);
    block_hook = NULL;

    /* The other end closing wakes the receiver, which then gets EPIPE. */
    block_hook = other_program_closes;
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE,
        b, TEST_USER_OUT + 8U, 64U) == -32);
    assert(wake_calls == 2U && woken_task == TEST_TASK_ID);
    assert(block_calls == 3U);
    block_hook = NULL;
    assert(dispatch_three(&sleep_context, STARSTRUCK_X64_SYSCALL_CLOSE,
        b, 0U, 0U) == 0);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
}

static void test_process_kill_needs_the_kill_right(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    struct starstruck_x64_syscall_context none = channel_context();
    uint32_t a = 0U, b = 0U, wait_only = 0U;
    int64_t handle;
    reset_fixture();
    spawn_result = 0;
    none.spawner = NULL;

    handle = dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U);
    assert(handle > 0);
    assert(dispatch_three(&none, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        (uint64_t)handle, 0U, 0U) == -38);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        0U, 0U, 0U) == -9);
    /* A channel is not a process; a wait-only copy may not kill. */
    create_channel(&context, &a, &b);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        a, 0U, 0U) == -22);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_DUPLICATE,
        (uint64_t)handle, STARSTRUCK_X64_PROCESS_RIGHT_WAIT, 0U) > 0);
    {
        uint32_t kind = 0U, rights = 0U, object = 0U;
        uint32_t candidate;
        for (candidate = STARSTRUCK_HANDLE_FIRST; candidate < 0x10020U; ++candidate) {
            if (starstruck_rust_handle_describe(&test_handles, candidate,
                    &kind, &rights, &object) == STARSTRUCK_HANDLE_OK &&
                kind == STARSTRUCK_X64_OBJECT_KIND_PROCESS &&
                rights == STARSTRUCK_X64_PROCESS_RIGHT_WAIT)
                wait_only = candidate;
        }
    }
    assert(wait_only != 0U);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        wait_only, 0U, 0U) == -13);
    assert(kill_calls == 0U);

    /* A child asleep in a receive is dropped from the waiter table. */
    test_objects.channel_waiters[3].endpoint = b;
    test_objects.channel_waiters[3].task_id = TEST_CHILD_TASK;
    test_objects.channel_waiters[5].endpoint = a;
    test_objects.channel_waiters[5].task_id = TEST_TASK_ID;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        (uint64_t)handle, 0U, 0U) == 0);
    assert(kill_calls == 1U);
    assert(test_objects.channel_waiters[3].task_id == 0U);
    assert(test_objects.channel_waiters[5].task_id == TEST_TASK_ID);
    /* Errors from the spawner come back as they are. */
    kill_result = -22;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_KILL,
        (uint64_t)handle, 0U, 0U) == -22);
}

static void test_kernel_object_callbacks(void)
{
    uint32_t a = 0U, b = 0U;
    reset_fixture();
    assert(starstruck_rust_channel_create(&test_channels, &a, &b) ==
        STARSTRUCK_CHANNEL_OK);
    assert(!starstruck_x64_kernel_object_retain(NULL,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a));
    assert(!starstruck_x64_kernel_object_retain(&test_objects, 3U, a));
    assert(!starstruck_x64_kernel_object_retain(&test_objects,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a ^ 0x10000U));
    assert(starstruck_x64_kernel_object_retain(&test_objects,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a));
    /* A store that is missing refuses its kind. */
    assert(!starstruck_x64_kernel_object_retain(&other_objects,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a));
    assert(!starstruck_x64_kernel_object_retain(&other_objects,
        STARSTRUCK_X64_OBJECT_KIND_PROCESS, TEST_PROCESS_OBJECT));
    /* Process objects go to the spawner. */
    assert(starstruck_x64_kernel_object_retain(&test_objects,
        STARSTRUCK_X64_OBJECT_KIND_PROCESS, TEST_PROCESS_OBJECT));
    assert(object_retains == 1U);
    starstruck_x64_kernel_object_release(&test_objects,
        STARSTRUCK_X64_OBJECT_KIND_PROCESS, TEST_PROCESS_OBJECT);
    assert(object_releases == 1U);
    /* Unknown kinds and a NULL context are ignored. */
    starstruck_x64_kernel_object_release(&test_objects, 3U, a);
    starstruck_x64_kernel_object_release(NULL, STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a);
    starstruck_x64_kernel_object_release(&other_objects,
        STARSTRUCK_X64_OBJECT_KIND_PROCESS, TEST_PROCESS_OBJECT);
    assert(object_releases == 1U);
    for (unsigned int i = 0U; i < 2U; ++i)
        starstruck_x64_kernel_object_release(&test_objects,
            STARSTRUCK_X64_OBJECT_KIND_CHANNEL, a);
    starstruck_x64_kernel_object_release(&test_objects,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, b);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
}

/* A stand-in WRAITH service on the other end of the kernel's channel. */
static uint32_t service_end;
static uint8_t service_answer;
static int32_t service_sequence_shift;
static uint32_t service_questions;

static int service_answers(void)
{
    uint8_t event[64], reply[16];
    uint32_t length = 0U, sequence;
    if (starstruck_rust_channel_receive(&test_channels, service_end, event,
            sizeof(event), &length) != STARSTRUCK_CHANNEL_OK)
        return 0;
    ++service_questions;
    assert(length == STARSTRUCK_WRAITH_EVENT_SIZE);
    /* Version 1, a launch, a sequence, about a new process from this one. */
    assert(event[0] == 1U && event[1] == 0U);
    assert(event[2] == STARSTRUCK_WRAITH_EVENT_LAUNCH && event[3] == 0U);
    memcpy(&sequence, event + 4, 4);
    assert(sequence != 0U);
    assert(event[24] == STARSTRUCK_WRAITH_ORIGIN_UNKNOWN);
    assert(event[28] == TEST_TASK_ID && event[29] == 0U);
    assert(event[48] == 64U && event[49] == 0U);
    if (service_answer == 0U)
        return 0;
    sequence = (uint32_t)((int32_t)sequence + service_sequence_shift);
    memset(reply, 0, sizeof(reply));
    reply[0] = 1U;
    reply[3] = 1U;
    memcpy(reply + 4, &sequence, 4);
    reply[8] = service_answer;
    assert(starstruck_rust_channel_send(&test_channels, service_end, reply,
        sizeof(reply)) == STARSTRUCK_CHANNEL_OK);
    return 1;
}

static void test_spawn_asks_wraith_first(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    struct starstruck_x64_wraith_monitor *monitor = &test_objects.wraith;
    reset_fixture();
    spawn_calls = 0U;
    spawn_result = 0;
    test_objects.scheduler = &test_scheduler;
    test_objects.ticks = &fake_ticks;
    service_answer = 0U;
    service_sequence_shift = 0;
    service_questions = 0U;

    /* No service since boot: programs start without a question. */
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(spawn_calls == 1U && monitor->asked == 0U && timed_block_calls == 0U);

    assert(starstruck_x64_wraith_register(&test_objects, &service_end) == 0);
    assert(service_end != 0U && monitor->armed == 1U &&
        monitor->timeout_ticks == STARSTRUCK_WRAITH_ANSWER_TIMEOUT_TICKS);
    {
        uint32_t second = 0U;
        assert(starstruck_x64_wraith_register(&test_objects, &second) == -16);
        assert(second == 0U);
    }

    /* Allowed: it starts. */
    timed_hook = service_answers;
    service_answer = STARSTRUCK_WRAITH_ANSWER_ALLOW;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(spawn_calls == 2U && service_questions == 1U);
    assert(monitor->asked == 1U && monitor->answered == 1U);
    assert(monitor->pending_sequence == 0U);

    /* Blocked: -EACCES, and the spawner is never called. */
    service_answer = STARSTRUCK_WRAITH_ANSWER_BLOCK;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(spawn_calls == 2U && monitor->answered == 2U);

    /*
     * An answer to another question is dropped and the wait goes on; with
     * nothing more, the deadline (2 s) ends it. Unknown origin, service
     * registered: not started.
     */
    service_answer = STARSTRUCK_WRAITH_ANSWER_ALLOW;
    service_sequence_shift = 1;
    timed_block_calls = 0U;
    fake_ticks = 5000U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(timed_block_calls == 2U && fake_ticks == 5000U + 200U);
    assert(monitor->unanswered == 1U && monitor->pending_sequence == 0U);
    service_sequence_shift = 0;

    /* A malformed answer counts as none. */
    service_answer = 3U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(monitor->unanswered == 2U && spawn_calls == 2U);

    /* A late answer left waiting is dropped before the next question. */
    service_answer = STARSTRUCK_WRAITH_ANSWER_BLOCK;
    timed_hook = NULL;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(service_answers() == 1);
    service_answer = STARSTRUCK_WRAITH_ANSWER_ALLOW;
    timed_hook = service_answers;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(spawn_calls == 3U);

    /* Without a clock nothing waits: no answer. */
    test_objects.ticks = NULL;
    timed_block_calls = 0U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(timed_block_calls == 0U);
    test_objects.ticks = &fake_ticks;
    assert(service_answers() == 1);

    /* The service gone: no wait at all, and still not started. */
    assert(starstruck_rust_channel_release(&test_channels, service_end) ==
        STARSTRUCK_CHANNEL_OK);
    timed_block_calls = 0U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -13);
    assert(timed_block_calls == 0U && monitor->service_gone == 1U);
    assert(spawn_calls == 3U);

    /* Reset (the boot self-test's clean-up): unarmed again, so it starts. */
    starstruck_x64_wraith_reset(&test_objects);
    assert(monitor->armed == 0U && monitor->kernel_endpoint == 0U);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 0);
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(spawn_calls == 4U);
    timed_hook = NULL;
}

static void test_process_control_is_for_wraith_only(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    uint32_t service_end_here = 0U, service_handle = 0U, other = 0U, ignored = 0U;
    reset_fixture();
    test_objects.scheduler = &test_scheduler;
    live_spawned_task = 41U;
    suspend_calls = resume_calls = direct_kill_calls = 0U;
    control_should_fail = 0;
    controlled_task = 0U;

    /* Argument checks come first. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        0U, 41U, 1U) == -9);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        5U, 0U, 1U) == -22);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        5U, 41U, 7U) == -22);

    /* An ordinary channel is not WRAITH's: refused, even before registering. */
    create_channel(&context, &other, &ignored);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        other, 41U, 1U) == -13);
    assert(starstruck_x64_wraith_register(&test_objects, &service_end_here) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        other, 41U, 1U) == -13);
    assert(suspend_calls == 0U);

    /* The service's end works. */
    assert(starstruck_rust_handle_insert(&test_handles,
        STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHTS,
        service_end_here, &service_handle) == STARSTRUCK_HANDLE_OK);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 41U, STARSTRUCK_X64_PROCESS_CONTROL_SUSPEND) == 0);
    assert(suspend_calls == 1U && controlled_task == 41U);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 41U, STARSTRUCK_X64_PROCESS_CONTROL_RESUME) == 0);
    assert(resume_calls == 1U);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 41U, STARSTRUCK_X64_PROCESS_CONTROL_END) == 0);
    assert(direct_kill_calls == 1U &&
        direct_kill_status == STARSTRUCK_X64_SPAWN_KILLED_STATUS);

    /* Only programs started with spawn, never itself. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 42U, 1U) == -3);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, TEST_TASK_ID, 1U) == -22);
    /* A program that already ended: -ESRCH. */
    control_should_fail = 1;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 41U, 1U) == -3);
    control_should_fail = 0;

    /* After the stand-in is forgotten, its handle no longer counts. */
    starstruck_x64_wraith_reset(&test_objects);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL,
        service_handle, 41U, 1U) == -13);
    assert(suspend_calls == 2U);
    live_spawned_task = 0U;
}

static void test_per_program_limits(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    uint32_t a = 0U, b = 0U;
    unsigned made = 0U;
    reset_fixture();
    spawn_calls = 0U;
    spawn_result = 0;

    /* Four whole channels (8 ends), then -EMFILE; the pool still has room. */
    for (;;) {
        int64_t result = dispatch_three(&context,
            STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE, TEST_USER_OUT, 0U, 0U);
        if (result != 0) {
            assert(result == -24);
            break;
        }
        ++made;
    }
    assert(made == 4U);
    assert(starstruck_rust_channel_pool_validate(&test_channels) == 4);
    /* Closing one end is not enough for a whole channel; two are. */
    memcpy(&a, test_out_bytes, 4);
    memcpy(&b, test_out_bytes + 4, 4);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, a, 0U, 0U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == -24);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CLOSE, b, 0U, 0U) == 0);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE,
        TEST_USER_OUT, 0U, 0U) == 0);

    /* Two children running: a third start waits (-EAGAIN), nothing loaded. */
    children_now = 2U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) == -11);
    assert(spawn_calls == 0U);
    children_now = 1U;
    assert(dispatch_spawn(&context, TEST_USER_BUFFER, 64U, 0U, 0U) > 0);
    assert(spawn_calls == 1U);
    children_now = 0U;
}

static int64_t dispatch_grow(struct starstruck_x64_syscall_context *context,
    uint64_t pages)
{
    return dispatch_three(context, STARSTRUCK_X64_SYSCALL_MEMORY_GROW,
        pages, 0U, 0U);
}

static void test_memory_grow_up_to_the_limit(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    const uint64_t heap = STARSTRUCK_ADDRESS_SPACE_HEAP_BASE;
    reset_fixture();

    /* 0 pages and more than the limit are refused before anything else. */
    assert(dispatch_grow(&context, 0U) == -22);
    assert(dispatch_grow(&context, 65U) == -12);
    assert(dispatch_grow(&context, UINT64_MAX) == -12);
    assert(root_enters == 0U);

    /* Granted: the first new page's address, inside the kernel's root. */
    grow_answer = heap;
    assert(dispatch_grow(&context, 2U) == (int64_t)heap);
    assert(grow_asked == 2U && root_enters == 1U && root_leaves == 1U);
    /* The limit counts what the program has: 2 + 62 fits, then no more. */
    grow_answer = heap + 2U * 4096U;
    assert(dispatch_grow(&context, 62U) == (int64_t)(heap + 2U * 4096U));
    assert(heap_now == 64U);
    assert(dispatch_grow(&context, 1U) == -12);
    assert(root_enters == 2U);

    /* Out of memory, or no way into the kernel's root: -ENOMEM. */
    heap_now = 0U;
    grow_answer = 0U;
    assert(dispatch_grow(&context, 1U) == -12);
    assert(root_enters == 3U && root_leaves == 3U);
    root_should_fail = 1;
    grow_answer = heap;
    assert(dispatch_grow(&context, 1U) == -12);
    assert(root_enters == 3U && heap_now == 0U);
    root_should_fail = 0;
}

static int sleep_woken_once;
static int wake_sleeper_once(void)
{
    if (sleep_woken_once)
        return 0;
    sleep_woken_once = 1;
    fake_ticks += 1U;
    return 1;
}

static void test_sleep_waits_until_its_deadline(void)
{
    struct starstruck_x64_syscall_context context = channel_context();
    reset_fixture();
    timed_block_calls = 0U;

    /* No timer count: nothing to wait by. */
    test_objects.ticks = NULL;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_SLEEP, 20U, 0U, 0U) == -38);
    test_objects.ticks = &fake_ticks;
    /* Over a minute is refused; 0 returns at once without sleeping. */
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_SLEEP, 60001U, 0U, 0U) == -22);
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_SLEEP, 0U, 0U, 0U) == 0);
    assert(timed_block_calls == 0U);
    /* 25 ms is 3 ticks: one sleep to the deadline. */
    fake_ticks = 1000U;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_SLEEP, 25U, 0U, 0U) == 0);
    assert(timed_block_calls == 1U && fake_ticks == 1003U);
    /* Woken early: it sleeps again until the same deadline. */
    sleep_woken_once = 0;
    timed_hook = wake_sleeper_once;
    assert(dispatch_three(&context, STARSTRUCK_X64_SYSCALL_SLEEP, 1000U, 0U, 0U) == 0);
    assert(timed_block_calls == 3U && fake_ticks == 1103U);
    timed_hook = NULL;
}

int main(void)
{
    test_successful_stdout_and_stderr();
    test_rejects_invalid_descriptor_and_length();
    test_rejects_bad_user_memory_and_copy_failure();
    test_reports_output_failure_and_zero_length();
    test_rejects_kernel_origin_frame_without_mutation();
    test_yield_success_and_scheduler_failure();
    test_unknown_syscall_returns_enosys();
    test_duplicate_then_close_moves_references();
    test_handle_arguments_are_checked_first();
    test_handle_calls_need_object_ops_and_a_table();
    test_duplicate_failures_leave_no_reference_behind();
    test_channel_round_trip();
    test_channel_rights_kinds_and_arguments();
    test_channel_create_failures_leave_nothing_behind();
    test_kernel_object_callbacks();
    test_spawn_checks_arguments_then_calls_the_spawner();
    test_spawn_asks_wraith_first();
    test_process_control_is_for_wraith_only();
    test_per_program_limits();
    test_memory_grow_up_to_the_limit();
    test_spawn_passes_limits_never_more_than_the_parent();
    test_sleep_waits_until_its_deadline();
    test_process_wait_returns_the_childs_status();
    test_channel_receive_sleeps_until_a_message();
    test_process_kill_needs_the_kill_right();
    test_connect_puts_one_end_in_each_table();
    test_connect_is_all_or_nothing();
    return 0;
}
