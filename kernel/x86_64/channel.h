#ifndef STARSTRUCK_X64_CHANNEL_H
#define STARSTRUCK_X64_CHANNEL_H

#include <stddef.h>
#include <stdint.h>

/*
 * Bounded message channels, implemented in Rust
 * (rust/kernel/src/channel.rs). See docs/architecture/ipc-channels.md.
 *
 * A channel is a pair of endpoints. Each endpoint id is non-zero, carries a
 * generation, and holds a reference count (one per handle). Messages are at
 * most 64 bytes; each inbox holds 4. Full inboxes refuse sends (EAGAIN).
 * The pool is opaque here; the caller serializes access.
 */

#define STARSTRUCK_CHANNEL_SLOTS 8U
#define STARSTRUCK_CHANNEL_QUEUE_DEPTH 4U
#define STARSTRUCK_CHANNEL_MESSAGE_MAX 64U

#define STARSTRUCK_CHANNEL_OK 0
#define STARSTRUCK_CHANNEL_EBADF (-9)
#define STARSTRUCK_CHANNEL_EAGAIN (-11)
#define STARSTRUCK_CHANNEL_ENOMEM (-12)
#define STARSTRUCK_CHANNEL_EINVAL (-22)
#define STARSTRUCK_CHANNEL_ENFILE (-23)
#define STARSTRUCK_CHANNEL_EPIPE (-32)
#define STARSTRUCK_CHANNEL_EMSGSIZE (-90)

struct starstruck_channel_pool {
    uint32_t storage[1122];
};

_Static_assert(sizeof(struct starstruck_channel_pool) == 4488U,
    "channel pools must match the Rust layout");
_Static_assert(_Alignof(struct starstruck_channel_pool) == 4U,
    "channel pools must match the Rust alignment");

int32_t starstruck_rust_channel_pool_init(struct starstruck_channel_pool *pool);

/* Both endpoints start with one reference each. */
int32_t starstruck_rust_channel_create(
    struct starstruck_channel_pool *pool,
    uint32_t *first_out,
    uint32_t *second_out);

int32_t starstruck_rust_channel_retain(
    struct starstruck_channel_pool *pool, uint32_t endpoint);

/* The last reference closes the endpoint and wipes its waiting messages. */
int32_t starstruck_rust_channel_release(
    struct starstruck_channel_pool *pool, uint32_t endpoint);

/* bytes is kernel memory; length may be 0 (bytes may then be NULL). */
int32_t starstruck_rust_channel_send(
    struct starstruck_channel_pool *pool,
    uint32_t endpoint,
    const uint8_t *bytes,
    size_t length);

/* A too-small buffer gives EMSGSIZE and leaves the message queued. */
int32_t starstruck_rust_channel_receive(
    struct starstruck_channel_pool *pool,
    uint32_t endpoint,
    uint8_t *buffer,
    size_t capacity,
    uint32_t *length_out);

/* The other endpoint of the same channel (what this one sends reaches), or
 * 0 for a malformed id. Says nothing about whether either end is open. */
uint32_t starstruck_rust_channel_peer(uint32_t endpoint);

/* Number of live channels, or STARSTRUCK_CHANNEL_EINVAL if the pool is bad. */
int32_t starstruck_rust_channel_pool_validate(
    const struct starstruck_channel_pool *pool);

#endif
