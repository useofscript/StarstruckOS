/*
 * Tests for the recovery loop guard (boot/state/recovery_guard.c).
 */
#include "recovery_guard.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int failures;
static unsigned long checks;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

#define OK STARSTRUCK_RECOVERY_GUARD_OK
#define SZ STARSTRUCK_RECOVERY_GUARD_SIZE
#define MAIN STARSTRUCK_RECOVERY_GUARD_IMAGE_MAIN
#define FALLBACK STARSTRUCK_RECOVERY_GUARD_IMAGE_FALLBACK
#define STOP STARSTRUCK_RECOVERY_GUARD_IMAGE_STOP
#define OWNER STARSTRUCK_RECOVERY_GUARD_REASON_OWNER
#define FAILED STARSTRUCK_RECOVERY_GUARD_REASON_FAILED_BOOT

typedef struct starstruck_recovery_guard_state state_t;
typedef struct starstruck_recovery_guard_decision decision_t;

static state_t make(uint64_t seq, uint8_t failed, uint8_t cycles, uint8_t last)
{
    state_t s;
    s.sequence = seq;
    s.failed_starts = failed;
    s.cycles = cycles;
    s.last_image = last;
    return s;
}

static int same(const state_t *a, const state_t *b)
{
    return a->sequence == b->sequence && a->failed_starts == b->failed_starts &&
           a->cycles == b->cycles && a->last_image == b->last_image;
}

static uint32_t crc_ref(const uint8_t *d, size_t n)
{
    uint32_t c = 0xffffffffu;
    size_t i;
    int k;
    for (i = 0; i < n; ++i) {
        c ^= d[i];
        for (k = 0; k < 8; ++k) {
            c = (c & 1u) ? (c >> 1) ^ 0xedb88320u : c >> 1;
        }
    }
    return ~c;
}

static void reseal(uint8_t *b)
{
    uint32_t c = crc_ref(b, 28);
    b[28] = (uint8_t)c;
    b[29] = (uint8_t)(c >> 8);
    b[30] = (uint8_t)(c >> 16);
    b[31] = (uint8_t)(c >> 24);
}

static void test_layout_and_round_trip(void)
{
    uint8_t b[SZ + 4];
    state_t s = make(UINT64_C(0x0102030405060708), 3, 7, FALLBACK), back;
    static const uint8_t head[19] = {'S', 'S', 'R', 'G', 1, 0, 32, 0,
                                     8, 7, 6, 5, 4, 3, 2, 1, 3, 7, 1};
    size_t i;

    CHECK(starstruck_recovery_guard_write(&s, b, sizeof b) == OK);
    CHECK(memcmp(b, head, sizeof head) == 0);
    for (i = 19; i < 28; ++i) {
        CHECK(b[i] == 0);
    }
    CHECK(((uint32_t)b[28] | ((uint32_t)b[29] << 8) | ((uint32_t)b[30] << 16) |
           ((uint32_t)b[31] << 24)) == crc_ref(b, 28));
    CHECK(starstruck_recovery_guard_parse(b, SZ, &back) == OK);
    CHECK(same(&s, &back));

    CHECK(starstruck_recovery_guard_write(&s, b, SZ - 1) == STARSTRUCK_RECOVERY_GUARD_ERR_SIZE);
    CHECK(starstruck_recovery_guard_write(0, b, SZ) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_write(&s, 0, SZ) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    s.last_image = STOP;
    CHECK(starstruck_recovery_guard_write(&s, b, SZ) == STARSTRUCK_RECOVERY_GUARD_ERR_VALUE);
}

static void test_parse_errors(void)
{
    uint8_t good[SZ], b[SZ];
    state_t s = make(5, 1, 1, MAIN), out;
    size_t bit, i;

    CHECK(starstruck_recovery_guard_write(&s, good, SZ) == OK);
    CHECK(starstruck_recovery_guard_parse(good, SZ - 1, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_SIZE);
    CHECK(starstruck_recovery_guard_parse(good, SZ + 1, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_SIZE);
    CHECK(starstruck_recovery_guard_parse(0, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_parse(good, SZ, 0) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);

    /* Every single-bit flip is refused. */
    for (bit = 0; bit < SZ * 8u; ++bit) {
        memcpy(b, good, SZ);
        b[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
        CHECK(starstruck_recovery_guard_parse(b, SZ, &out) != OK);
    }

    /* Field errors with a fixed-up CRC. */
    memcpy(b, good, SZ); b[0] = 'X'; reseal(b);
    CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_MAGIC);
    memcpy(b, good, SZ); b[4] = 2; reseal(b);
    CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_VERSION);
    memcpy(b, good, SZ); b[6] = 64; reseal(b);
    CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_SIZE);
    for (i = 19; i < 28; ++i) {
        memcpy(b, good, SZ); b[i] = 1; reseal(b);
        CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_RESERVED);
    }
    for (i = 2; i < 256; ++i) {
        memcpy(b, good, SZ); b[18] = (uint8_t)i; reseal(b);
        CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_VALUE);
    }
    memcpy(b, good, SZ); b[28] ^= 1;
    CHECK(starstruck_recovery_guard_parse(b, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_CHECKSUM);
}

static void test_select(void)
{
    uint8_t a[SZ], b[SZ], bad[SZ];
    state_t sa = make(10, 1, 0, MAIN), sb = make(11, 2, 1, FALLBACK), out;

    starstruck_recovery_guard_write(&sa, a, SZ);
    starstruck_recovery_guard_write(&sb, b, SZ);
    memcpy(bad, b, SZ);
    bad[9] ^= 0x10;

    CHECK(starstruck_recovery_guard_select(a, SZ, b, SZ, &out) == OK && same(&out, &sb));
    CHECK(starstruck_recovery_guard_select(b, SZ, a, SZ, &out) == OK && same(&out, &sb));
    CHECK(starstruck_recovery_guard_select(a, SZ, bad, SZ, &out) == OK && same(&out, &sa));
    CHECK(starstruck_recovery_guard_select(bad, SZ, a, SZ, &out) == OK && same(&out, &sa));
    CHECK(starstruck_recovery_guard_select(0, 0, b, SZ, &out) == OK && same(&out, &sb));
    CHECK(starstruck_recovery_guard_select(bad, SZ, bad, SZ, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_NO_COPY);
    CHECK(starstruck_recovery_guard_select(0, 0, 0, 0, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_NO_COPY);
    CHECK(starstruck_recovery_guard_select(a, SZ, b, SZ, 0) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);

    /* Wrap-safe sequence: UINT64_MAX then 0. */
    sa = make(UINT64_MAX, 1, 0, MAIN);
    sb = make(0, 2, 0, MAIN);
    starstruck_recovery_guard_write(&sa, a, SZ);
    starstruck_recovery_guard_write(&sb, b, SZ);
    CHECK(starstruck_recovery_guard_select(a, SZ, b, SZ, &out) == OK && same(&out, &sb));
    /* Equal sequence prefers A. */
    sb = make(UINT64_MAX, 2, 0, MAIN);
    starstruck_recovery_guard_write(&sb, b, SZ);
    CHECK(starstruck_recovery_guard_select(a, SZ, b, SZ, &out) == OK && same(&out, &sa));
}

static void test_decide_table(void)
{
    state_t s, init;
    decision_t d;
    uint8_t f;

    starstruck_recovery_guard_initial(&init);
    CHECK(init.sequence == 0 && init.failed_starts == 0 && init.cycles == 0 && init.last_image == MAIN);

    for (f = 0; f < 8; ++f) {
        int fb;
        for (fb = 0; fb <= 1; ++fb) {
            enum starstruck_recovery_guard_image want;
            s = make(40, f, 0, MAIN);
            CHECK(starstruck_recovery_guard_decide(&s, OWNER, fb, &d) == OK);
            if (f < 2) {
                want = MAIN;
            } else if (fb && f < 4) {
                want = FALLBACK;
            } else {
                want = STOP;
            }
            CHECK(d.image == want);
            if (want == STOP) {
                CHECK(same(&d.next, &s));
                CHECK(!d.auto_repairs_allowed);
            } else {
                CHECK(d.next.sequence == 41);
                CHECK(d.next.failed_starts == f + 1);
                CHECK(d.next.last_image == (uint8_t)want);
                CHECK(d.next.cycles == 0); /* owner's choice is not a cycle */
                CHECK(d.auto_repairs_allowed);
            }
        }
    }

    /* A failed boot counts a cycle only at the start of a trip. */
    s = make(1, 0, 0, MAIN);
    CHECK(starstruck_recovery_guard_decide(&s, FAILED, 1, &d) == OK);
    CHECK(d.next.cycles == 1 && d.next.failed_starts == 1 && d.auto_repairs_allowed);
    s = d.next;
    CHECK(starstruck_recovery_guard_decide(&s, FAILED, 1, &d) == OK);
    CHECK(d.next.cycles == 1 && d.next.failed_starts == 2);

    /* Auto repairs stop at the cycle limit. */
    s = make(1, 0, 2, MAIN);
    CHECK(starstruck_recovery_guard_decide(&s, FAILED, 1, &d) == OK);
    CHECK(d.next.cycles == 3 && !d.auto_repairs_allowed && d.image == MAIN);
    s = make(1, 0, 2, MAIN);
    CHECK(starstruck_recovery_guard_decide(&s, OWNER, 1, &d) == OK);
    CHECK(d.next.cycles == 2 && d.auto_repairs_allowed);

    /* Counters saturate instead of wrapping. */
    s = make(1, 0, 255, MAIN);
    CHECK(starstruck_recovery_guard_decide(&s, FAILED, 1, &d) == OK);
    CHECK(d.next.cycles == 255 && !d.auto_repairs_allowed);

    /* Bad arguments. */
    s = make(1, 0, 0, MAIN);
    CHECK(starstruck_recovery_guard_decide(0, OWNER, 1, &d) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_decide(&s, OWNER, 1, 0) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_decide(&s, (enum starstruck_recovery_guard_reason)0, 1, &d) ==
          STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_decide(&s, (enum starstruck_recovery_guard_reason)3, 1, &d) ==
          STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    s.last_image = STOP;
    CHECK(starstruck_recovery_guard_decide(&s, OWNER, 1, &d) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
}

static void test_events(void)
{
    state_t s = make(9, 3, 2, FALLBACK), out;

    CHECK(starstruck_recovery_guard_recovery_up(&s, &out) == OK);
    CHECK(out.failed_starts == 0 && out.cycles == 2 && out.sequence == 10 && out.last_image == FALLBACK);
    CHECK(starstruck_recovery_guard_owner_retry(&s, &out) == OK);
    CHECK(out.failed_starts == 0 && out.cycles == 2 && out.sequence == 10);
    CHECK(starstruck_recovery_guard_system_healthy(&s, &out) == OK);
    CHECK(out.failed_starts == 0 && out.cycles == 0 && out.sequence == 10);

    CHECK(starstruck_recovery_guard_recovery_up(0, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    CHECK(starstruck_recovery_guard_system_healthy(&s, 0) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
    s.last_image = 7;
    CHECK(starstruck_recovery_guard_owner_retry(&s, &out) == STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT);
}

/* Deterministic generator. */
static uint64_t rng_state = UINT64_C(0x5353524721);
static uint32_t rnd(void)
{
    rng_state = rng_state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(rng_state >> 33);
}

/*
 * Simulate a machine whose recovery images crash with random odds, with
 * power cuts that may lose a write, and check the guard never lets the
 * loader start recovery more than MAIN_TRIES + FALLBACK_TRIES times in a
 * row without either recovery coming up or the owner choosing.
 */
static void test_simulated_loops(void)
{
    unsigned int run;
    unsigned long stops = 0, fallbacks = 0, ups = 0;

    for (run = 0; run < 20000u; ++run) {
        uint8_t copy[2][SZ];
        int valid[2] = {0, 0};
        int fb = (int)(rnd() % 2u);
        unsigned int main_crash = rnd() % 101u;     /* percent */
        unsigned int fallback_crash = rnd() % 101u;
        unsigned int in_a_row = 0, step;
        int newest = 0;
        state_t s;

        starstruck_recovery_guard_initial(&s);
        starstruck_recovery_guard_write(&s, copy[0], SZ);
        valid[0] = 1;

        for (step = 0; step < 40u; ++step) {
            state_t cur;
            decision_t d;
            int target, crashed;

            CHECK(starstruck_recovery_guard_select(valid[0] ? copy[0] : 0, SZ,
                                                   valid[1] ? copy[1] : 0, SZ, &cur) == OK);
            CHECK(starstruck_recovery_guard_decide(&cur, (rnd() & 1u) ? FAILED : OWNER, fb, &d) == OK);
            if (d.image == STOP) {
                ++stops;
                CHECK(in_a_row <= STARSTRUCK_RECOVERY_GUARD_MAIN_TRIES +
                                      STARSTRUCK_RECOVERY_GUARD_FALLBACK_TRIES);
                break;
            }
            /* Write the older copy (and flush) before starting. */
            target = newest ^ 1;
            CHECK(starstruck_recovery_guard_write(&d.next, copy[target], SZ) == OK);
            valid[target] = 1;
            newest = target;
            ++in_a_row;
            CHECK(in_a_row <= STARSTRUCK_RECOVERY_GUARD_MAIN_TRIES +
                                  STARSTRUCK_RECOVERY_GUARD_FALLBACK_TRIES);
            if (d.image == FALLBACK) {
                ++fallbacks;
            }
            crashed = (rnd() % 100u) < (d.image == MAIN ? main_crash : fallback_crash);
            if (!crashed) {
                state_t up;
                ++ups;
                CHECK(starstruck_recovery_guard_recovery_up(&d.next, &up) == OK);
                /* A power cut may lose this write; then the start counts. */
                if (rnd() % 4u != 0u) {
                    int t2 = newest ^ 1;
                    CHECK(starstruck_recovery_guard_write(&up, copy[t2], SZ) == OK);
                    valid[t2] = 1;
                    newest = t2;
                    in_a_row = 0;
                }
            }
        }
    }
    CHECK(stops > 1000u);
    CHECK(fallbacks > 1000u);
    CHECK(ups > 1000u);
}

int main(void)
{
    test_layout_and_round_trip();
    test_parse_errors();
    test_select();
    test_decide_table();
    test_events();
    test_simulated_loops();
    if (failures != 0u) {
        (void)fprintf(stderr, "recovery guard tests failed: %u of %lu checks\n", failures, checks);
        return 1;
    }
    (void)printf("recovery guard tests passed (%lu checks)\n", checks);
    return 0;
}
