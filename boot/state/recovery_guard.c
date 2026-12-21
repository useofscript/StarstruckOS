#include "recovery_guard.h"

/* Offsets in the 32-byte record. */
#define OFF_MAGIC 0u
#define OFF_VERSION 4u
#define OFF_SIZE 6u
#define OFF_SEQUENCE 8u
#define OFF_FAILED 16u
#define OFF_CYCLES 17u
#define OFF_LAST_IMAGE 18u
#define OFF_RESERVED 19u /* 19..27 must be zero */
#define OFF_CRC 28u

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* CRC-32 (IEEE), bit by bit, no table. */
static uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xffffffffu;
    size_t i;
    for (i = 0; i < size; ++i) {
        unsigned int bit;
        crc ^= data[i];
        for (bit = 0; bit < 8u; ++bit) {
            uint32_t mask = (uint32_t)0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

/* Wrap-safe: candidate is newer when it is ahead by less than half range. */
static int sequence_is_newer(uint64_t candidate, uint64_t reference)
{
    const uint64_t delta = candidate - reference;
    return delta != 0u && delta < (UINT64_C(1) << 63);
}

static uint8_t bump(uint8_t value)
{
    return value == 0xffu ? value : (uint8_t)(value + 1u);
}

static int state_ok(const struct starstruck_recovery_guard_state *s)
{
    return s->last_image == STARSTRUCK_RECOVERY_GUARD_IMAGE_MAIN ||
           s->last_image == STARSTRUCK_RECOVERY_GUARD_IMAGE_FALLBACK;
}

void starstruck_recovery_guard_initial(struct starstruck_recovery_guard_state *out)
{
    if (out == 0) {
        return;
    }
    out->sequence = 0;
    out->failed_starts = 0;
    out->cycles = 0;
    out->last_image = STARSTRUCK_RECOVERY_GUARD_IMAGE_MAIN;
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_parse(
    const uint8_t *data, size_t size, struct starstruck_recovery_guard_state *out)
{
    size_t i;
    struct starstruck_recovery_guard_state s;

    if (data == 0 || out == 0) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT;
    }
    if (size != STARSTRUCK_RECOVERY_GUARD_SIZE) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_SIZE;
    }
    if (get32(data + OFF_MAGIC) != STARSTRUCK_RECOVERY_GUARD_MAGIC) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_MAGIC;
    }
    if (get16(data + OFF_VERSION) != STARSTRUCK_RECOVERY_GUARD_VERSION) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_VERSION;
    }
    if (get16(data + OFF_SIZE) != STARSTRUCK_RECOVERY_GUARD_SIZE) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_SIZE;
    }
    if (get32(data + OFF_CRC) != crc32(data, OFF_CRC)) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_CHECKSUM;
    }
    for (i = OFF_RESERVED; i < OFF_CRC; ++i) {
        if (data[i] != 0u) {
            return STARSTRUCK_RECOVERY_GUARD_ERR_RESERVED;
        }
    }
    s.sequence = get64(data + OFF_SEQUENCE);
    s.failed_starts = data[OFF_FAILED];
    s.cycles = data[OFF_CYCLES];
    s.last_image = data[OFF_LAST_IMAGE];
    if (!state_ok(&s)) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_VALUE;
    }
    *out = s;
    return STARSTRUCK_RECOVERY_GUARD_OK;
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_select(
    const uint8_t *copy_a, size_t size_a, const uint8_t *copy_b, size_t size_b,
    struct starstruck_recovery_guard_state *out)
{
    struct starstruck_recovery_guard_state a, b;
    int a_ok, b_ok;

    if (out == 0) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT;
    }
    a_ok = copy_a != 0 &&
           starstruck_recovery_guard_parse(copy_a, size_a, &a) == STARSTRUCK_RECOVERY_GUARD_OK;
    b_ok = copy_b != 0 &&
           starstruck_recovery_guard_parse(copy_b, size_b, &b) == STARSTRUCK_RECOVERY_GUARD_OK;
    if (!a_ok && !b_ok) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_NO_COPY;
    }
    if (a_ok && b_ok) {
        *out = sequence_is_newer(b.sequence, a.sequence) ? b : a;
    } else {
        *out = a_ok ? a : b;
    }
    return STARSTRUCK_RECOVERY_GUARD_OK;
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_write(
    const struct starstruck_recovery_guard_state *state, uint8_t *out, size_t out_size)
{
    size_t i;

    if (state == 0 || out == 0) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT;
    }
    if (out_size < STARSTRUCK_RECOVERY_GUARD_SIZE) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_SIZE;
    }
    if (!state_ok(state)) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_VALUE;
    }
    for (i = 0; i < STARSTRUCK_RECOVERY_GUARD_SIZE; ++i) {
        out[i] = 0;
    }
    put32(out + OFF_MAGIC, STARSTRUCK_RECOVERY_GUARD_MAGIC);
    put16(out + OFF_VERSION, STARSTRUCK_RECOVERY_GUARD_VERSION);
    put16(out + OFF_SIZE, STARSTRUCK_RECOVERY_GUARD_SIZE);
    put64(out + OFF_SEQUENCE, state->sequence);
    out[OFF_FAILED] = state->failed_starts;
    out[OFF_CYCLES] = state->cycles;
    out[OFF_LAST_IMAGE] = state->last_image;
    put32(out + OFF_CRC, crc32(out, OFF_CRC));
    return STARSTRUCK_RECOVERY_GUARD_OK;
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_decide(
    const struct starstruck_recovery_guard_state *state,
    enum starstruck_recovery_guard_reason reason, int fallback_available,
    struct starstruck_recovery_guard_decision *out)
{
    struct starstruck_recovery_guard_state next;
    uint8_t failed;

    if (state == 0 || out == 0 || !state_ok(state) ||
        (reason != STARSTRUCK_RECOVERY_GUARD_REASON_OWNER &&
         reason != STARSTRUCK_RECOVERY_GUARD_REASON_FAILED_BOOT)) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT;
    }

    next = *state;
    failed = state->failed_starts;
    out->next = *state;

    if (failed < STARSTRUCK_RECOVERY_GUARD_MAIN_TRIES) {
        next.last_image = STARSTRUCK_RECOVERY_GUARD_IMAGE_MAIN;
    } else if (fallback_available &&
               failed < STARSTRUCK_RECOVERY_GUARD_MAIN_TRIES +
                            STARSTRUCK_RECOVERY_GUARD_FALLBACK_TRIES) {
        next.last_image = STARSTRUCK_RECOVERY_GUARD_IMAGE_FALLBACK;
    } else {
        out->image = STARSTRUCK_RECOVERY_GUARD_IMAGE_STOP;
        out->auto_repairs_allowed = 0;
        return STARSTRUCK_RECOVERY_GUARD_OK;
    }

    /* Count the start before it happens: if it crashes, the count stays. */
    next.failed_starts = bump(failed);
    if (reason == STARSTRUCK_RECOVERY_GUARD_REASON_FAILED_BOOT && failed == 0u) {
        /* A new trip into recovery, not a retry of a crashed recovery. */
        next.cycles = bump(state->cycles);
    }
    next.sequence = state->sequence + 1u;

    out->image = (enum starstruck_recovery_guard_image)next.last_image;
    out->auto_repairs_allowed = next.cycles < STARSTRUCK_RECOVERY_GUARD_CYCLE_LIMIT;
    out->next = next;
    return STARSTRUCK_RECOVERY_GUARD_OK;
}

static enum starstruck_recovery_guard_result change(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out, int clear_cycles)
{
    struct starstruck_recovery_guard_state next;

    if (state == 0 || out == 0 || !state_ok(state)) {
        return STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT;
    }
    next = *state;
    next.failed_starts = 0;
    if (clear_cycles) {
        next.cycles = 0;
    }
    next.sequence = state->sequence + 1u;
    *out = next;
    return STARSTRUCK_RECOVERY_GUARD_OK;
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_recovery_up(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out)
{
    return change(state, out, 0);
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_system_healthy(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out)
{
    return change(state, out, 1);
}

enum starstruck_recovery_guard_result starstruck_recovery_guard_owner_retry(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out)
{
    return change(state, out, 0);
}
