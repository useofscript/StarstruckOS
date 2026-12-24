/*
 * Parity checks for the Rust syscall argument policy against the C headers
 * the dispatcher and address-space code use. If a constant drifts on either
 * side, one of these boundary checks fails.
 */
#include <assert.h>
#include <stdint.h>

#include "address_space.h"
#include "channel.h"
#include "syscall.h"
#include "syscall_args.h"
#include "wraith_hooks.h"

#define BASE STARSTRUCK_ADDRESS_SPACE_USER_BASE
#define LIMIT STARSTRUCK_ADDRESS_SPACE_USER_LIMIT
#define MAX_WRITE STARSTRUCK_X64_SYSCALL_MAX_WRITE

static void test_decode_matches_syscall_numbers(void)
{
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_EXIT) ==
        STARSTRUCK_X64_SYSCALL_KIND_EXIT);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_WRITE) ==
        STARSTRUCK_X64_SYSCALL_KIND_WRITE);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_YIELD) ==
        STARSTRUCK_X64_SYSCALL_KIND_YIELD);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_CLOSE) ==
        STARSTRUCK_X64_SYSCALL_KIND_CLOSE);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_DUPLICATE) ==
        STARSTRUCK_X64_SYSCALL_KIND_DUPLICATE);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_CHANNEL_CREATE) ==
        STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_CREATE);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_CHANNEL_SEND) ==
        STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_SEND);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_CHANNEL_RECEIVE) ==
        STARSTRUCK_X64_SYSCALL_KIND_CHANNEL_RECEIVE);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_SPAWN) ==
        STARSTRUCK_X64_SYSCALL_KIND_SPAWN);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_PROCESS_WAIT) ==
        STARSTRUCK_X64_SYSCALL_KIND_PROCESS_WAIT);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_PROCESS_KILL) ==
        STARSTRUCK_X64_SYSCALL_KIND_PROCESS_KILL);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_PROCESS_CONTROL) ==
        STARSTRUCK_X64_SYSCALL_KIND_PROCESS_CONTROL);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_MEMORY_GROW) ==
        STARSTRUCK_X64_SYSCALL_KIND_MEMORY_GROW);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_SLEEP) ==
        STARSTRUCK_X64_SYSCALL_KIND_SLEEP);
    assert(starstruck_rust_syscall_decode(14U) ==
        STARSTRUCK_X64_SYSCALL_KIND_UNKNOWN);
    assert(starstruck_rust_syscall_sleep_ticks(25U) == 3);
    assert(starstruck_rust_syscall_sleep_ticks(60001U) == -22);
    assert(starstruck_rust_syscall_process_control_check(5U, 17U,
        STARSTRUCK_X64_PROCESS_CONTROL_END) == 5);
    assert(starstruck_rust_syscall_process_control_check(5U, 0U, 1U) == -22);
    assert(starstruck_rust_syscall_process_control_check(5U, 17U, 4U) == -22);
    assert(starstruck_rust_syscall_process_control_check(0U, 17U, 1U) == -9);
    assert(starstruck_rust_syscall_process_kill_check(5U) == 5);
    assert(starstruck_rust_syscall_process_kill_check(0U) == -9);
    assert(starstruck_rust_syscall_process_wait_check(
        5U, STARSTRUCK_ADDRESS_SPACE_USER_BASE) == 5);
    assert(starstruck_rust_syscall_process_wait_check(
        5U, STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - 4U) == -14);
    assert(starstruck_rust_syscall_spawn_check(
        STARSTRUCK_ADDRESS_SPACE_USER_BASE, 64U, 0U, 0U) == 0);
    assert(starstruck_rust_syscall_spawn_check(
        STARSTRUCK_ADDRESS_SPACE_USER_BASE, 64U * 1024U + 1U, 0U, 0U) == -7);
    assert(starstruck_rust_syscall_handle_check(0U) == -9);
    assert(starstruck_rust_syscall_handle_check(UINT32_MAX) == (int64_t)UINT32_MAX);
    assert(starstruck_rust_syscall_handle_check((uint64_t)UINT32_MAX + 1U) == -9);
    assert(starstruck_rust_syscall_rights_check(0xFFU) == 0xFF);
    assert(starstruck_rust_syscall_rights_check(0x100U) == -22);
    assert(starstruck_rust_syscall_decode(STARSTRUCK_X64_SYSCALL_VECTOR) ==
        STARSTRUCK_X64_SYSCALL_KIND_UNKNOWN);
    /* Upper bits are not ignored. */
    assert(starstruck_rust_syscall_decode((1ULL << 32) | 1U) ==
        STARSTRUCK_X64_SYSCALL_KIND_UNKNOWN);
    assert(starstruck_rust_syscall_decode(UINT64_MAX) ==
        STARSTRUCK_X64_SYSCALL_KIND_UNKNOWN);
}

static void test_write_length_matches_header_limit(void)
{
    assert(starstruck_rust_syscall_write_check(1U, BASE, MAX_WRITE, 1U) ==
        (int64_t)MAX_WRITE);
    assert(starstruck_rust_syscall_write_check(1U, BASE, MAX_WRITE + 1U, 1U) ==
        -22);
    assert(starstruck_rust_syscall_write_check(2U, BASE, 0U, 0U) == 0);
}

static void test_write_window_matches_address_space(void)
{
    assert(starstruck_rust_syscall_write_check(1U, BASE, 1U, 1U) == 1);
    assert(starstruck_rust_syscall_write_check(1U, BASE - 1U, 1U, 1U) == -14);
    assert(starstruck_rust_syscall_write_check(1U, LIMIT - 1U, 1U, 1U) == 1);
    assert(starstruck_rust_syscall_write_check(1U, LIMIT, 1U, 1U) == -14);
    assert(starstruck_rust_syscall_write_check(1U, LIMIT - MAX_WRITE,
        MAX_WRITE, 1U) == (int64_t)MAX_WRITE);
    assert(starstruck_rust_syscall_write_check(1U, LIMIT - MAX_WRITE + 1U,
        MAX_WRITE, 1U) == -14);
    assert(starstruck_rust_syscall_write_check(1U, UINT64_MAX, MAX_WRITE, 1U) ==
        -14);
}

static void test_write_error_order(void)
{
    assert(starstruck_rust_syscall_write_check(0U, BASE, 1U, 1U) == -9);
    assert(starstruck_rust_syscall_write_check(3U, 0U, UINT64_MAX, 0U) == -9);
    assert(starstruck_rust_syscall_write_check(1U, 0U, MAX_WRITE + 1U, 0U) ==
        -22);
    assert(starstruck_rust_syscall_write_check(1U, 0U, 1U, 0U) == -5);
    assert(starstruck_rust_syscall_write_check(1U, 0U, 1U, 1U) == -14);
}

static void test_channel_checks_match_headers(void)
{
    uint64_t window = 99U;
    const uint64_t max = STARSTRUCK_CHANNEL_MESSAGE_MAX;

    assert(starstruck_rust_syscall_channel_pair_check(BASE) == 0);
    assert(starstruck_rust_syscall_channel_pair_check(LIMIT - 8U) == 0);
    assert(starstruck_rust_syscall_channel_pair_check(LIMIT - 7U) == -14);
    assert(starstruck_rust_syscall_channel_send_check(7U, BASE, max) == 7);
    assert(starstruck_rust_syscall_channel_send_check(7U, BASE, max + 1U) == -90);
    assert(starstruck_rust_syscall_channel_send_check(7U, LIMIT - max, max) == 7);
    assert(starstruck_rust_syscall_channel_send_check(7U, LIMIT - max + 1U, max) == -14);
    assert(starstruck_rust_syscall_channel_receive_check(
        7U, LIMIT - max, UINT64_MAX, &window) == 7 && window == max);
    assert(starstruck_rust_syscall_channel_receive_check(
        0U, BASE, 8U, &window) == -9 && window == 0U);
}

/* The WRAITH hook records, as the kernel's C code will use them. */
static void test_wraith_hook_records(void)
{
    uint8_t event[STARSTRUCK_WRAITH_EVENT_SIZE];
    uint8_t answer[STARSTRUCK_WRAITH_ANSWER_SIZE] = {0};
    uint32_t sequence = 0U;

    assert(starstruck_rust_wraith_encode_launch(event, 5U, 9U, 100U,
        STARSTRUCK_WRAITH_ORIGIN_LOCAL_BUILD, 2U, 0U, 0U, 4096U) == 0);
    assert(event[0] == 1U && event[2] == STARSTRUCK_WRAITH_EVENT_LAUNCH);
    assert(event[4] == 5U && event[8] == 9U && event[24] == 3U);
    assert(starstruck_rust_wraith_encode_launch(event, 0U, 9U, 100U,
        STARSTRUCK_WRAITH_ORIGIN_LOCAL_BUILD, 2U, 0U, 0U, 4096U) == -22);
    assert(starstruck_rust_wraith_encode_guarded(event, 6U, 9U, 0U,
        STARSTRUCK_WRAITH_GUARD_DEBUGGER_ATTACH, 4U, 0U) == 0);
    assert(event[2] == STARSTRUCK_WRAITH_EVENT_GUARDED);
    assert(starstruck_rust_wraith_encode_notice(event,
        STARSTRUCK_WRAITH_EVENT_FILE_CHANGE, 9U, 0U,
        STARSTRUCK_WRAITH_FILE_DELETE, STARSTRUCK_WRAITH_FILE_OWNERS, 0U) == 0);
    assert(event[4] == 0U && event[24] == STARSTRUCK_WRAITH_FILE_DELETE);

    answer[0] = 1U;
    answer[2] = 0x00U;
    answer[3] = 0x01U;
    answer[4] = 6U;
    answer[8] = STARSTRUCK_WRAITH_ANSWER_BLOCK;
    assert(starstruck_rust_wraith_decode_answer(answer, sizeof(answer),
        &sequence) == STARSTRUCK_WRAITH_ANSWER_BLOCK && sequence == 6U);
    answer[8] = 7U;
    assert(starstruck_rust_wraith_decode_answer(answer, sizeof(answer),
        &sequence) == STARSTRUCK_WRAITH_ANSWER_NONE);

    assert(starstruck_rust_wraith_launch_without_answer(
        STARSTRUCK_WRAITH_ORIGIN_FROM_OUTSIDE, 0U) == STARSTRUCK_WRAITH_ANSWER_ALLOW);
    assert(starstruck_rust_wraith_launch_without_answer(
        STARSTRUCK_WRAITH_ORIGIN_FROM_OUTSIDE, 1U) == STARSTRUCK_WRAITH_ANSWER_BLOCK);
    assert(starstruck_rust_wraith_launch_without_answer(
        STARSTRUCK_WRAITH_ORIGIN_BASE_SYSTEM, 1U) == STARSTRUCK_WRAITH_ANSWER_ALLOW);
}

int main(void)
{
    test_wraith_hook_records();
    test_decode_matches_syscall_numbers();
    test_channel_checks_match_headers();
    test_write_length_matches_header_limit();
    test_write_window_matches_address_space();
    test_write_error_order();
    return 0;
}
