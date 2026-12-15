/*
 * C-side checks for the Rust channel pool: the opaque size matches, the
 * constants match, and a full send/receive/close cycle works through the
 * C ABI the kernel will use.
 */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "channel.h"

static struct starstruck_channel_pool pool;

static void test_round_trip_and_close(void)
{
    uint32_t a = 0U, b = 0U, length = 0U;
    uint8_t message[STARSTRUCK_CHANNEL_MESSAGE_MAX + 1U];
    uint8_t buffer[STARSTRUCK_CHANNEL_MESSAGE_MAX];

    memset(&pool, 0xA5, sizeof(pool));
    assert(starstruck_rust_channel_pool_validate(&pool) == STARSTRUCK_CHANNEL_EINVAL);
    assert(starstruck_rust_channel_pool_init(&pool) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_pool_validate(&pool) == 0);
    assert(starstruck_rust_channel_create(&pool, &a, &b) == STARSTRUCK_CHANNEL_OK);
    assert(a != 0U && b != 0U && a != b);

    memset(message, 0x5C, sizeof(message));
    assert(starstruck_rust_channel_send(&pool, a, message,
        STARSTRUCK_CHANNEL_MESSAGE_MAX + 1U) == STARSTRUCK_CHANNEL_EMSGSIZE);
    for (uint32_t i = 0U; i < STARSTRUCK_CHANNEL_QUEUE_DEPTH; ++i)
        assert(starstruck_rust_channel_send(&pool, a, message,
            STARSTRUCK_CHANNEL_MESSAGE_MAX) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_send(&pool, a, message, 1U) ==
        STARSTRUCK_CHANNEL_EAGAIN);

    assert(starstruck_rust_channel_receive(&pool, b, buffer, 1U, &length) ==
        STARSTRUCK_CHANNEL_EMSGSIZE);
    assert(starstruck_rust_channel_receive(&pool, b, buffer, sizeof(buffer),
        &length) == STARSTRUCK_CHANNEL_OK);
    assert(length == STARSTRUCK_CHANNEL_MESSAGE_MAX);
    assert(memcmp(buffer, message, length) == 0);
    assert(starstruck_rust_channel_receive(&pool, a, buffer, sizeof(buffer),
        &length) == STARSTRUCK_CHANNEL_EAGAIN);

    assert(starstruck_rust_channel_retain(&pool, b) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_release(&pool, a) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_send(&pool, b, message, 1U) ==
        STARSTRUCK_CHANNEL_EPIPE);
    for (uint32_t i = 1U; i < STARSTRUCK_CHANNEL_QUEUE_DEPTH; ++i)
        assert(starstruck_rust_channel_receive(&pool, b, buffer, sizeof(buffer),
            &length) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_receive(&pool, b, buffer, sizeof(buffer),
        &length) == STARSTRUCK_CHANNEL_EPIPE);
    assert(starstruck_rust_channel_release(&pool, b) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_pool_validate(&pool) == 1);
    assert(starstruck_rust_channel_release(&pool, b) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_pool_validate(&pool) == 0);
    assert(starstruck_rust_channel_release(&pool, b) == STARSTRUCK_CHANNEL_EBADF);
}

static void test_pool_limit(void)
{
    uint32_t a = 0U, b = 0U;
    assert(starstruck_rust_channel_pool_init(&pool) == STARSTRUCK_CHANNEL_OK);
    for (uint32_t i = 0U; i < STARSTRUCK_CHANNEL_SLOTS; ++i)
        assert(starstruck_rust_channel_create(&pool, &a, &b) == STARSTRUCK_CHANNEL_OK);
    assert(starstruck_rust_channel_create(&pool, &a, &b) == STARSTRUCK_CHANNEL_ENFILE);
    assert(a == 0U && b == 0U);
    assert(starstruck_rust_channel_pool_validate(&pool) ==
        (int32_t)STARSTRUCK_CHANNEL_SLOTS);
}

int main(void)
{
    test_round_trip_and_close();
    test_pool_limit();
    return 0;
}
