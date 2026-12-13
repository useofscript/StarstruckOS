#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "syscall.h"
#include "address_space.h"
#include "scheduler.h"
#include "user_process.h"

#define TEST_USER_ENTRY (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x100U)
#define TEST_USER_STACK (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x800U)
#define TEST_USER_BUFFER (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x200U)
#define TEST_ROOT_PHYSICAL 0x12345000ULL

static struct starstruck_address_space test_space;
static struct starstruck_x64_user_process test_process;
static struct starstruck_x64_scheduler test_scheduler;
static struct starstruck_x64_scheduler_task test_task;
static struct starstruck_x64_syscall_context test_context;
static uint8_t user_payload[STARSTRUCK_X64_SYSCALL_MAX_WRITE];
static char output_payload[STARSTRUCK_X64_SYSCALL_MAX_WRITE];
static size_t output_length;
static unsigned int copy_calls;
static unsigned int write_calls;
static unsigned int yield_calls;
static int copy_succeeds;
static int write_succeeds;
static int yield_succeeds;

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
    if (space != &test_space || length != 1U)
        return 0;
    if (address == TEST_USER_ENTRY)
        return access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                          STARSTRUCK_VMM_USER_ACCESS_EXECUTE);
    if (address == TEST_USER_STACK - 1U)
        return access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                          STARSTRUCK_VMM_USER_ACCESS_WRITE);
    return 0;
}

int starstruck_address_space_copy_from_user(
    struct starstruck_address_space *space,
    void *destination,
    uint64_t source,
    size_t length)
{
    size_t i;
    ++copy_calls;
    if (!copy_succeeds || space != &test_space ||
        source != TEST_USER_BUFFER || length > sizeof(user_payload))
        return 0;
    for (i = 0U; i < length; ++i)
        ((uint8_t *)destination)[i] = user_payload[i];
    return 1;
}

int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process)
{
    return process == &test_process;
}

struct starstruck_address_space *starstruck_x64_user_process_address_space(
    const struct starstruck_x64_user_process *process)
{
    return process == &test_process ? &test_space : NULL;
}

int starstruck_x64_user_process_is_bound_to(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return process == &test_process &&
        scheduler == &test_scheduler && task_id == 7U;
}

int starstruck_x64_user_process_matches_snapshot(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_user_process *snapshot)
{
    return process == &test_process &&
        snapshot == &test_task.user_process_snapshot;
}

int starstruck_x64_scheduler_yield_current(
    struct starstruck_x64_scheduler *scheduler)
{
    ++yield_calls;
    return scheduler == &test_scheduler && yield_succeeds;
}

void starstruck_x64_scheduler_exit_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t status)
{
    (void)scheduler;
    (void)status;
    for (;;)
        ;
}

static int test_write(
    void *context,
    const char *bytes,
    size_t length)
{
    size_t i;
    ++write_calls;
    if (context != &test_context || !write_succeeds ||
        length > sizeof(output_payload))
        return 0;
    for (i = 0U; i < length; ++i)
        output_payload[i] = bytes[i];
    output_length = length;
    return 1;
}

static void reset_test_state(void)
{
    size_t i;

    test_space.vmm.root_physical_address = TEST_ROOT_PHYSICAL;
    test_process.address_space = &test_space;
    test_process.entry = TEST_USER_ENTRY;
    test_process.stack_pointer = TEST_USER_STACK;
    test_process.scheduler = &test_scheduler;
    test_process.scheduler_task_id = 7U;
    test_process.task_bound = 1U;
    test_process.initialized = 1U;

    test_task.scheduler = &test_scheduler;
    test_task.address_space = &test_space;
    test_task.user_process = &test_process;
    test_task.user_process_snapshot = test_process;
    test_task.id = 7U;
    test_task.occupied = 1U;

    test_scheduler.current = &test_task;
    test_scheduler.current_task_id = 7U;
    test_scheduler.active_cr3 = TEST_ROOT_PHYSICAL;
    test_scheduler.cr3_switching_enabled = 1U;
    test_scheduler.initialized = 1U;

    test_context.scheduler = &test_scheduler;
    test_context.write = test_write;
    test_context.write_context = &test_context;

    output_length = 0U;
    copy_calls = 0U;
    write_calls = 0U;
    yield_calls = 0U;
    copy_succeeds = 1;
    write_succeeds = 1;
    yield_succeeds = 1;
    for (i = 0U; i < sizeof(user_payload); ++i)
        user_payload[i] = (uint8_t)"hello"[i % 5U];
}

static struct starstruck_x64_interrupt_frame make_frame(uint64_t number)
{
    struct starstruck_x64_interrupt_frame frame = {0};
    frame.vector = STARSTRUCK_X64_SYSCALL_VECTOR;
    frame.error_code = 0U;
    frame.instruction_pointer = TEST_USER_ENTRY;
    frame.code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;
    frame.rflags = 0x202U;
    frame.stack_pointer = TEST_USER_STACK;
    frame.stack_segment = STARSTRUCK_X64_USER_DATA_SELECTOR;
    frame.rax = number;
    return frame;
}

static void test_write_success(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = 5U;

    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == 5);
    assert(copy_calls == 1U);
    assert(write_calls == 1U);
    assert(output_length == 5U);
    assert(output_payload[0] == 'h');
    assert(output_payload[1] == 'e');
    assert(output_payload[2] == 'l');
    assert(output_payload[3] == 'l');
    assert(output_payload[4] == 'o');
}

static void test_write_rejects_invalid_descriptor(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 3U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = 5U;

    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -9);
    assert(copy_calls == 0U);
    assert(write_calls == 0U);
}

static void test_write_rejects_oversized_length(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = STARSTRUCK_X64_SYSCALL_MAX_WRITE + 1U;

    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -22);
    assert(copy_calls == 0U);
    assert(write_calls == 0U);
}

static void test_write_rejects_invalid_user_ranges(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U;
    frame.rdx = 5U;
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -14);
    assert(copy_calls == 0U);

    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - 2U;
    frame.rdx = 5U;
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -14);
    assert(copy_calls == 0U);
}

static void test_write_reports_copy_and_output_failures(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    copy_succeeds = 0;
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = 5U;
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -14);
    assert(copy_calls == 1U);
    assert(write_calls == 0U);

    reset_test_state();
    write_succeeds = 0;
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 2U;
    frame.rsi = TEST_USER_BUFFER;
    frame.rdx = 5U;
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -5);
    assert(copy_calls == 1U);
    assert(write_calls == 1U);
}

static void test_zero_length_write_is_noop(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.rdi = 1U;
    frame.rsi = 0U;
    frame.rdx = 0U;

    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert(frame.rax == 0U);
    assert(copy_calls == 0U);
    assert(write_calls == 0U);
}

static void test_yield_and_unknown_syscall(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_YIELD);
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert(frame.rax == 0U);
    assert(yield_calls == 1U);

    frame = make_frame(99U);
    assert(starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert((int64_t)frame.rax == -38);
}

static void test_invalid_origin_is_rejected_without_mutation(void)
{
    struct starstruck_x64_interrupt_frame frame;
    reset_test_state();
    frame = make_frame(STARSTRUCK_X64_SYSCALL_WRITE);
    frame.code_segment = 0x08U;
    frame.rax = 0xABCDEFU;

    assert(!starstruck_x64_syscall_dispatch(&test_context, &frame));
    assert(frame.rax == 0xABCDEFU);
    assert(copy_calls == 0U);
    assert(write_calls == 0U);
}

int main(void)
{
    test_write_success();
    test_write_rejects_invalid_descriptor();
    test_write_rejects_oversized_length();
    test_write_rejects_invalid_user_ranges();
    test_write_reports_copy_and_output_failures();
    test_zero_length_write_is_noop();
    test_yield_and_unknown_syscall();
    test_invalid_origin_is_rejected_without_mutation();
    return 0;
}
