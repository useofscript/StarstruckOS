#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "address_space.h"
#include "scheduler.h"
#include "syscall.h"
#include "user_process.h"
#include "user_process_state.h"

#define TEST_USER_CODE (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x1000ULL)
#define TEST_USER_STACK (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x3000ULL)
#define TEST_USER_BUFFER (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x2000ULL)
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
    return 0;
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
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
        &test_scheduler, capture_write, &captured_length
    };
    struct starstruck_x64_interrupt_frame frame;
    reset_fixture();
    reset_frame(&frame);
    frame.rax = UINT64_MAX;
    assert(starstruck_x64_syscall_dispatch(&context, &frame));
    assert((int64_t)frame.rax == -38);
    assert(write_calls == 0U);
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
    return 0;
}
