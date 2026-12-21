#include "update_slots.h"
#include "boot_state.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int failures;
static unsigned int checks;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

#define A STARSTRUCK_UPDATE_SLOT_A
#define B STARSTRUCK_UPDATE_SLOT_B
#define NONE STARSTRUCK_UPDATE_NO_SLOT

static struct starstruck_update_state fresh(void)
{
    struct starstruck_update_state s;

    CHECK(starstruck_update_initial(3, 100, &s) == STARSTRUCK_UPDATE_OK);
    return s;
}

/* Install a new release in B as a trial. */
static struct starstruck_update_state staged(uint32_t svn, uint8_t attempts)
{
    struct starstruck_update_state s = fresh();
    struct starstruck_update_state c;
    struct starstruck_update_state t;

    CHECK(starstruck_update_clear_slot(&s, B, &c) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_stage_trial(&c, B, svn, 200, attempts, &t) ==
          STARSTRUCK_UPDATE_OK);
    return t;
}

static void test_initial(void)
{
    struct starstruck_update_state s = fresh();
    struct starstruck_update_boot_decision d;

    CHECK(starstruck_update_state_valid(&s));
    CHECK(s.default_slot == A && s.trial_slot == NONE);
    CHECK(s.minimum_svn == 3);
    CHECK(starstruck_update_slot_bootable(&s, A));
    CHECK(!starstruck_update_slot_bootable(&s, B));
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_DEFAULT && d.slot == A);
    CHECK(d.write_needed == 0 && d.slot_if_write_fails == A);
    CHECK(starstruck_update_initial(0, 0, NULL) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
}

static void test_successful_update(void)
{
    struct starstruck_update_state s = staged(4, 0);
    struct starstruck_update_state h;
    struct starstruck_update_boot_decision d;

    CHECK(s.trial_slot == B && s.max_trial_attempts == 2);
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_TRIAL && d.slot == B);
    CHECK(d.write_needed == 1 && d.slot_if_write_fails == A);
    CHECK(d.next_state.trial_attempts == 1);
    CHECK(d.next_state.sequence == s.sequence + 1);
    /* Health checkpoint before the attempt was recorded: nothing to do. */
    CHECK(starstruck_update_mark_healthy(&s, B, &h) == STARSTRUCK_UPDATE_UNCHANGED);
    CHECK(starstruck_update_mark_healthy(&d.next_state, B, &h) == STARSTRUCK_UPDATE_OK);
    CHECK(h.default_slot == B && h.trial_slot == NONE && h.trial_attempts == 0);
    CHECK(h.minimum_svn == 4);
    CHECK(h.last_event == STARSTRUCK_UPDATE_EVENT_TRIAL_HEALTHY);
    /* Old release (SVN 3) is now below the floor; new one is the default. */
    CHECK(!starstruck_update_slot_bootable(&h, A));
    CHECK(starstruck_update_choose_boot(&h, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_DEFAULT && d.slot == B && !d.write_needed);
    /* Booting the default and marking healthy writes nothing. */
    CHECK(starstruck_update_mark_healthy(&h, B, &s) == STARSTRUCK_UPDATE_UNCHANGED);
}

static void test_same_svn_keeps_old_release_as_fallback(void)
{
    struct starstruck_update_state s = staged(3, 0);
    struct starstruck_update_state h;
    struct starstruck_update_boot_decision d;

    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_mark_healthy(&d.next_state, B, &h) == STARSTRUCK_UPDATE_OK);
    CHECK(h.minimum_svn == 3);
    CHECK(starstruck_update_slot_bootable(&h, A));
    /* New default becomes damaged: the old release is still there. */
    h.slot_flags[B] |= STARSTRUCK_UPDATE_SLOT_BAD;
    CHECK(starstruck_update_choose_boot(&h, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_FALLBACK && d.slot == A && !d.write_needed);
}

static void test_failed_update_rolls_back(void)
{
    struct starstruck_update_state s = staged(4, 0);
    struct starstruck_update_boot_decision d;
    unsigned int boot;

    for (boot = 0; boot < 2; ++boot) {
        CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
        CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_TRIAL && d.slot == B);
        s = d.next_state; /* booted, never reached the health checkpoint */
    }
    CHECK(s.trial_attempts == 2);
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_ROLLED_BACK && d.slot == A);
    CHECK(d.write_needed == 1 && d.slot_if_write_fails == A);
    CHECK(d.next_state.trial_slot == NONE);
    CHECK(d.next_state.default_slot == A);
    CHECK(d.next_state.minimum_svn == 3);
    CHECK(d.next_state.slot_flags[B] ==
          (STARSTRUCK_UPDATE_SLOT_VALID | STARSTRUCK_UPDATE_SLOT_BAD));
    CHECK(d.next_state.last_event == STARSTRUCK_UPDATE_EVENT_TRIAL_ROLLED_BACK);
    s = d.next_state;
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_DEFAULT && d.slot == A && !d.write_needed);
    /* The bad slot is not a fallback, even if A breaks. */
    s.slot_flags[A] |= STARSTRUCK_UPDATE_SLOT_BAD;
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_RECOVERY && d.slot == NONE);
}

static void test_attempt_limits(void)
{
    struct starstruck_update_state s = staged(4, 1);
    struct starstruck_update_boot_decision d;

    CHECK(s.max_trial_attempts == 1);
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_TRIAL);
    CHECK(starstruck_update_choose_boot(&d.next_state, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_ROLLED_BACK);

    s = staged(4, STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS);
    CHECK(s.max_trial_attempts == STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS);
    {
        struct starstruck_update_state f = fresh();
        struct starstruck_update_state c;
        struct starstruck_update_state t;

        CHECK(starstruck_update_clear_slot(&f, B, &c) == STARSTRUCK_UPDATE_OK);
        CHECK(starstruck_update_stage_trial(&c, B, 4, 1,
                  STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS + 1, &t) ==
              STARSTRUCK_UPDATE_ERR_ARGUMENT);
    }
}

static void test_updater_rules(void)
{
    struct starstruck_update_state s = fresh();
    struct starstruck_update_state n;
    struct starstruck_update_state c;

    /* Never touch the running release. */
    CHECK(starstruck_update_clear_slot(&s, A, &n) == STARSTRUCK_UPDATE_ERR_DEFAULT_SLOT);
    CHECK(starstruck_update_stage_trial(&s, A, 4, 1, 0, &n) ==
          STARSTRUCK_UPDATE_ERR_DEFAULT_SLOT);
    /* Must clear before staging. */
    CHECK(starstruck_update_clear_slot(&s, B, &c) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_stage_trial(&c, B, 4, 1, 0, &n) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_stage_trial(&n, B, 5, 2, 0, &c) ==
          STARSTRUCK_UPDATE_ERR_NOT_CLEARED);
    /* Older than the floor. */
    CHECK(starstruck_update_clear_slot(&s, B, &c) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_stage_trial(&c, B, 2, 1, 0, &n) ==
          STARSTRUCK_UPDATE_ERR_ROLLBACK);
    /* Clearing a pending trial's slot ends the trial. */
    s = staged(4, 0);
    CHECK(starstruck_update_clear_slot(&s, B, &n) == STARSTRUCK_UPDATE_OK);
    CHECK(n.trial_slot == NONE && n.slot_flags[B] == 0 && n.slot_svn[B] == 0);
    CHECK(starstruck_update_state_valid(&n));
    /* Bad arguments. */
    CHECK(starstruck_update_clear_slot(&s, 2, &n) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
    CHECK(starstruck_update_clear_slot(&s, B, NULL) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
    CHECK(starstruck_update_mark_healthy(&s, NONE, &n) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
    CHECK(starstruck_update_clear_slot(NULL, B, &n) == STARSTRUCK_UPDATE_ERR_STATE);
}

static void test_cancel(void)
{
    struct starstruck_update_state s = staged(4, 0);
    struct starstruck_update_state n;
    struct starstruck_update_boot_decision d;

    CHECK(starstruck_update_cancel_trial(&s, &n) == STARSTRUCK_UPDATE_OK);
    CHECK(n.trial_slot == NONE);
    CHECK(!starstruck_update_slot_bootable(&n, B));
    CHECK(starstruck_update_choose_boot(&n, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_DEFAULT && d.slot == A);
    CHECK(starstruck_update_cancel_trial(&n, &s) == STARSTRUCK_UPDATE_UNCHANGED);
}

static void test_invalid_states(void)
{
    struct starstruck_update_state s;
    struct starstruck_update_boot_decision d;

    s = fresh(); s.default_slot = 2;
    CHECK(!starstruck_update_state_valid(&s));
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_ERR_STATE);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_RECOVERY && d.slot == NONE);
    s = fresh(); s.trial_slot = A;
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.trial_slot = B; /* B empty */
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.trial_attempts = 1; /* attempts without a trial */
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.max_trial_attempts = 0;
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.max_trial_attempts = STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS + 1;
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.slot_flags[A] |= 0x4u;
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.slot_flags[B] = STARSTRUCK_UPDATE_SLOT_BAD; /* bad but not valid */
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.slot_svn[B] = 1; /* details in an empty slot */
    CHECK(!starstruck_update_state_valid(&s));
    s = fresh(); s.last_event = 99;
    CHECK(!starstruck_update_state_valid(&s));
    s = staged(4, 0); s.minimum_svn = 5; /* trial below floor */
    CHECK(!starstruck_update_state_valid(&s));
    s = staged(4, 2); s.trial_attempts = 3;
    CHECK(!starstruck_update_state_valid(&s));
    CHECK(!starstruck_update_state_valid(NULL));
    CHECK(starstruck_update_choose_boot(&s, NULL) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
}

static void test_encoding(void)
{
    struct starstruck_update_state s = staged(4, 3);
    struct starstruck_update_state back;
    uint8_t bytes[STARSTRUCK_UPDATE_STATE_SIZE];
    uint8_t copy[STARSTRUCK_UPDATE_STATE_SIZE];
    unsigned int i;
    unsigned int bit;

    s.sequence = UINT64_C(0x0102030405060708);
    s.slot_release_id[A] = UINT64_C(0xA1A2A3A4A5A6A7A8);
    CHECK(starstruck_update_state_encode(&s, bytes) == STARSTRUCK_UPDATE_OK);
    CHECK(bytes[0] == 0x53 && bytes[1] == 0x53 && bytes[2] == 0x55 && bytes[3] == 0x53);
    CHECK(bytes[8] == 0x08 && bytes[15] == 0x01); /* little-endian */
    CHECK(bytes[16] == A && bytes[17] == B && bytes[19] == 3);
    CHECK(starstruck_update_state_decode(bytes, sizeof(bytes), &back) == 1);
    CHECK(memcmp(&back, &s, sizeof(s)) == 0);
    CHECK(starstruck_update_state_decode(bytes, sizeof(bytes) - 1, &back) == 0);
    CHECK(starstruck_update_state_decode(NULL, sizeof(bytes), &back) == 0);

    /* Every single-bit change is caught. */
    for (i = 0; i < sizeof(bytes); ++i) {
        for (bit = 0; bit < 8; ++bit) {
            memcpy(copy, bytes, sizeof(copy));
            copy[i] ^= (uint8_t)(1u << bit);
            CHECK(starstruck_update_state_decode(copy, sizeof(copy), &back) == 0);
        }
    }
    /* A correct CRC over an inconsistent state is still refused. */
    memcpy(copy, bytes, sizeof(copy));
    copy[17] = A; /* trial == default */
    {
        uint32_t crc = starstruck_boot_state_crc32(copy, 60);

        copy[60] = (uint8_t)crc; copy[61] = (uint8_t)(crc >> 8);
        copy[62] = (uint8_t)(crc >> 16); copy[63] = (uint8_t)(crc >> 24);
    }
    CHECK(starstruck_update_state_decode(copy, sizeof(copy), &back) == 0);
    s.default_slot = 7;
    CHECK(starstruck_update_state_encode(&s, bytes) == STARSTRUCK_UPDATE_ERR_STATE);
}

static void test_load(void)
{
    struct starstruck_update_state s0 = fresh();
    struct starstruck_update_state s1;
    struct starstruck_update_state out;
    uint8_t c0[STARSTRUCK_UPDATE_STATE_SIZE];
    uint8_t c1[STARSTRUCK_UPDATE_STATE_SIZE];
    uint8_t junk[STARSTRUCK_UPDATE_STATE_SIZE];

    memset(junk, 0xA5, sizeof(junk));
    CHECK(starstruck_update_clear_slot(&s0, B, &s1) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_encode(&s0, c0) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_encode(&s1, c1) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_load(c0, sizeof(c0), c1, sizeof(c1), &out) == 1);
    CHECK(out.sequence == s1.sequence);
    CHECK(starstruck_update_state_load(c1, sizeof(c1), c0, sizeof(c0), &out) == 0);
    CHECK(out.sequence == s1.sequence);
    CHECK(starstruck_update_state_load(c0, sizeof(c0), junk, sizeof(junk), &out) == 0);
    CHECK(out.sequence == s0.sequence);
    CHECK(starstruck_update_state_load(junk, sizeof(junk), c1, sizeof(c1), &out) == 1);
    CHECK(starstruck_update_state_load(junk, sizeof(junk), NULL, 0, &out) == -1);
    CHECK(out.sequence == 0);
    /* Sequence wrap: 0 is newer than UINT64_MAX. */
    s0.sequence = UINT64_MAX;
    s1.sequence = 0;
    CHECK(starstruck_update_state_encode(&s0, c0) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_encode(&s1, c1) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_load(c0, sizeof(c0), c1, sizeof(c1), &out) == 1);
}

/* Update to B (same SVN 3, release 200) that proved healthy. */
static struct starstruck_update_state updated_to_b(uint32_t svn)
{
    struct starstruck_update_state s = staged(svn, 0);
    struct starstruck_update_state h;
    struct starstruck_update_boot_decision d;

    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_mark_healthy(&d.next_state, B, &h) == STARSTRUCK_UPDATE_OK);
    CHECK(h.default_slot == B);
    return h;
}

static void test_owner_rollback(void)
{
    struct starstruck_update_state s = updated_to_b(3);
    struct starstruck_update_state r;
    struct starstruck_update_state h;
    struct starstruck_update_state x;
    struct starstruck_update_boot_decision d;

    CHECK(starstruck_update_stage_rollback(&s, &r) == STARSTRUCK_UPDATE_OK);
    CHECK(r.trial_slot == A && r.default_slot == B && r.trial_attempts == 0);
    CHECK(r.last_event == STARSTRUCK_UPDATE_EVENT_ROLLBACK_STAGED);
    CHECK(r.sequence == s.sequence + 1);
    CHECK(starstruck_update_trial_is_rollback(&r));
    CHECK(!starstruck_update_trial_is_rollback(&s));
    /* The current release is untouched. */
    CHECK(r.slot_flags[B] == STARSTRUCK_UPDATE_SLOT_VALID && r.slot_release_id[B] == 200);
    /* Only one change at a time. */
    CHECK(starstruck_update_stage_rollback(&r, &x) == STARSTRUCK_UPDATE_ERR_TRIAL_PENDING);

    /* It boots as a trial, then becomes the default. */
    CHECK(starstruck_update_choose_boot(&r, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_TRIAL && d.slot == A);
    CHECK(d.slot_if_write_fails == B);
    CHECK(starstruck_update_mark_healthy(&d.next_state, A, &h) == STARSTRUCK_UPDATE_OK);
    CHECK(h.default_slot == A && h.trial_slot == NONE);
    CHECK(h.last_event == STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE);
    CHECK(h.minimum_svn == 3);
    /* The newer release stays as a way forward again. */
    CHECK(starstruck_update_slot_bootable(&h, B));
    CHECK(starstruck_update_stage_rollback(&h, &x) == STARSTRUCK_UPDATE_OK);
    CHECK(x.trial_slot == B && !starstruck_update_trial_is_rollback(&x));
}

static void test_rollback_that_no_longer_starts(void)
{
    struct starstruck_update_state s = updated_to_b(3);
    struct starstruck_update_boot_decision d;
    unsigned int i;

    CHECK(starstruck_update_stage_rollback(&s, &s) == STARSTRUCK_UPDATE_OK);
    for (i = 0; i < 2; ++i) {
        CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
        CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_TRIAL && d.slot == A);
        s = d.next_state; /* never reaches the health checkpoint */
    }
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind == STARSTRUCK_UPDATE_BOOT_ROLLED_BACK && d.slot == B);
    CHECK(d.next_state.default_slot == B);
    CHECK(d.next_state.slot_flags[A] ==
          (STARSTRUCK_UPDATE_SLOT_VALID | STARSTRUCK_UPDATE_SLOT_BAD));
    CHECK(starstruck_update_stage_rollback(&d.next_state, &s) ==
          STARSTRUCK_UPDATE_ERR_PREVIOUS_BAD);
}

static void test_rollback_refusals(void)
{
    struct starstruck_update_state s = fresh();
    struct starstruck_update_state t;
    struct starstruck_update_state x;

    /* First install: nothing to go back to. */
    CHECK(starstruck_update_stage_rollback(&s, &x) == STARSTRUCK_UPDATE_ERR_NO_PREVIOUS);
    /* The update fixed security holes (SVN 3 -> 4): going back is refused. */
    s = updated_to_b(4);
    CHECK(s.minimum_svn == 4);
    CHECK(starstruck_update_stage_rollback(&s, &x) == STARSTRUCK_UPDATE_ERR_ROLLBACK);
    CHECK(x.sequence == s.sequence && x.trial_slot == NONE); /* unchanged */
    /* A pending update must be finished or cancelled first. */
    t = staged(3, 0);
    CHECK(starstruck_update_stage_rollback(&t, &x) == STARSTRUCK_UPDATE_ERR_TRIAL_PENDING);
    /* Bad input. */
    CHECK(starstruck_update_stage_rollback(&s, NULL) == STARSTRUCK_UPDATE_ERR_ARGUMENT);
    CHECK(starstruck_update_stage_rollback(NULL, &x) == STARSTRUCK_UPDATE_ERR_STATE);
    t = s;
    t.default_slot = 7;
    CHECK(starstruck_update_stage_rollback(&t, &x) == STARSTRUCK_UPDATE_ERR_STATE);
}

static void test_cancel_rollback_keeps_release(void)
{
    struct starstruck_update_state s = updated_to_b(3);
    struct starstruck_update_state r;
    struct starstruck_update_state c;

    CHECK(starstruck_update_stage_rollback(&s, &r) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_cancel_trial(&r, &c) == STARSTRUCK_UPDATE_OK);
    CHECK(c.trial_slot == NONE && c.default_slot == B);
    CHECK(c.slot_flags[A] == STARSTRUCK_UPDATE_SLOT_VALID);
    CHECK(starstruck_update_slot_bootable(&c, A));
    /* Can be asked for again later. */
    CHECK(starstruck_update_stage_rollback(&c, &r) == STARSTRUCK_UPDATE_OK);
}

static void test_rollback_events_round_trip(void)
{
    struct starstruck_update_state s = updated_to_b(3);
    struct starstruck_update_state out;
    uint8_t buf[STARSTRUCK_UPDATE_STATE_SIZE];

    CHECK(starstruck_update_stage_rollback(&s, &s) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_encode(&s, buf) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_decode(buf, sizeof(buf), &out));
    CHECK(out.last_event == STARSTRUCK_UPDATE_EVENT_ROLLBACK_STAGED);
    s.last_event = STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE;
    CHECK(starstruck_update_state_valid(&s));
    s.last_event = STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE + 1u;
    CHECK(!starstruck_update_state_valid(&s));
}

/*
 * Simulation: many updates, some good and some broken, with the power cut
 * at random moments. Storage is two copies; a cut during a write destroys
 * the copy being written. Checks that:
 *  - only VALID, not BAD, not-too-old slots are ever booted;
 *  - a broken release is booted at most max_trial_attempts times;
 *  - the machine never ends up without a bootable release.
 */
struct sim {
    uint8_t copy[2][STARSTRUCK_UPDATE_STATE_SIZE];
    int newest;
    uint64_t rng;
    /* What each slot really contains on disk. */
    uint64_t disk_release[2];
    int disk_works[2];
    int disk_complete[2];
    /* Per release id: boots while broken. */
    unsigned int broken_boots[64];
    unsigned int boots;
    unsigned int rollbacks;
    unsigned int updates_kept;
    unsigned int power_cuts;
    unsigned int owner_rollbacks;
    unsigned int rollbacks_done;
};

static uint32_t rnd(struct sim *sim, uint32_t n)
{
    sim->rng ^= sim->rng << 13;
    sim->rng ^= sim->rng >> 7;
    sim->rng ^= sim->rng << 17;
    return (uint32_t)(sim->rng % n);
}

/* Returns 1 if the write reached the disk. */
static int sim_write(struct sim *sim, const struct starstruck_update_state *s)
{
    const int target = 1 - sim->newest;
    struct starstruck_update_state check;

    if (rnd(sim, 20) == 0) {
        ++sim->power_cuts;
        memset(sim->copy[target], 0xFF, 32); /* torn write */
        return 0;
    }
    CHECK(starstruck_update_state_encode(s, sim->copy[target]) == STARSTRUCK_UPDATE_OK);
    sim->newest = target;
    CHECK(starstruck_update_state_load(sim->copy[0], STARSTRUCK_UPDATE_STATE_SIZE,
                                       sim->copy[1], STARSTRUCK_UPDATE_STATE_SIZE,
                                       &check) == target);
    return 1;
}

static int sim_load(struct sim *sim, struct starstruck_update_state *s)
{
    const int which = starstruck_update_state_load(
        sim->copy[0], STARSTRUCK_UPDATE_STATE_SIZE,
        sim->copy[1], STARSTRUCK_UPDATE_STATE_SIZE, s);

    CHECK(which >= 0);
    if (which < 0)
        return 0;
    sim->newest = which;
    return 1;
}

static void sim_boot(struct sim *sim)
{
    struct starstruck_update_state s;
    struct starstruck_update_state h;
    struct starstruck_update_boot_decision d;
    uint8_t slot;
    uint64_t rel;

    if (!sim_load(sim, &s))
        return;
    CHECK(starstruck_update_choose_boot(&s, &d) == STARSTRUCK_UPDATE_OK);
    CHECK(d.kind != STARSTRUCK_UPDATE_BOOT_RECOVERY);
    slot = d.slot;
    if (d.write_needed) {
        if (d.kind == STARSTRUCK_UPDATE_BOOT_ROLLED_BACK)
            ++sim->rollbacks;
        if (sim_write(sim, &d.next_state))
            s = d.next_state;
        else
            slot = d.slot_if_write_fails;
    }
    if (slot == NONE)
        return;
    CHECK(starstruck_update_slot_bootable(&s, slot));
    CHECK(sim->disk_complete[slot]);
    rel = sim->disk_release[slot];
    CHECK(s.slot_release_id[slot] == rel);
    ++sim->boots;
    if (!sim->disk_works[slot]) {
        ++sim->broken_boots[rel % 64u];
        CHECK(sim->broken_boots[rel % 64u] <= STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS);
        return; /* hangs or crashes before the health checkpoint */
    }
    if (rnd(sim, 10) == 0) {
        ++sim->power_cuts; /* cut before the health checkpoint */
        return;
    }
    if (starstruck_update_mark_healthy(&s, slot, &h) == STARSTRUCK_UPDATE_OK) {
        if (sim_write(sim, &h)) {
            if (h.last_event == STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE)
                ++sim->rollbacks_done;
            else
                ++sim->updates_kept;
        }
    }
}

static void sim_update(struct sim *sim, uint64_t release_id)
{
    struct starstruck_update_state s;
    struct starstruck_update_state c;
    struct starstruck_update_state t;
    uint8_t slot;

    if (!sim_load(sim, &s))
        return;
    slot = (uint8_t)(1u - s.default_slot);
    CHECK(starstruck_update_clear_slot(&s, slot, &c) == STARSTRUCK_UPDATE_OK);
    if (!sim_write(sim, &c))
        return;
    /* Writing the release itself; a cut here leaves the slot half-written. */
    sim->disk_complete[slot] = 0;
    sim->disk_release[slot] = release_id;
    if (rnd(sim, 8) == 0) {
        ++sim->power_cuts;
        return;
    }
    sim->disk_complete[slot] = 1;
    sim->disk_works[slot] = rnd(sim, 3) != 0; /* one in three updates is broken */
    sim->broken_boots[release_id % 64u] = 0;
    CHECK(starstruck_update_stage_trial(&c, slot, s.minimum_svn + rnd(sim, 2),
                                        release_id, 0, &t) == STARSTRUCK_UPDATE_OK);
    (void)sim_write(sim, &t);
}

/* The owner presses Roll back. Only releases that ran well are offered. */
static void sim_owner_rollback(struct sim *sim)
{
    struct starstruck_update_state s;
    struct starstruck_update_state r;
    int result;
    uint8_t previous;

    if (!sim_load(sim, &s))
        return;
    previous = (uint8_t)(1u - s.default_slot);
    result = starstruck_update_stage_rollback(&s, &r);
    if (result != STARSTRUCK_UPDATE_OK) {
        CHECK(result == STARSTRUCK_UPDATE_ERR_TRIAL_PENDING ||
              result == STARSTRUCK_UPDATE_ERR_NO_PREVIOUS ||
              result == STARSTRUCK_UPDATE_ERR_PREVIOUS_BAD ||
              result == STARSTRUCK_UPDATE_ERR_ROLLBACK);
        return;
    }
    CHECK(r.slot_svn[previous] >= r.minimum_svn);
    CHECK(sim->disk_complete[previous] && sim->disk_works[previous]);
    if (sim_write(sim, &r))
        ++sim->owner_rollbacks;
}

static void test_simulation(void)
{
    struct sim sim;
    struct starstruck_update_state s;
    uint64_t release = 1;
    unsigned int step;

    memset(&sim, 0, sizeof(sim));
    sim.rng = UINT64_C(0x9E3779B97F4A7C15);
    CHECK(starstruck_update_initial(1, release, &s) == STARSTRUCK_UPDATE_OK);
    CHECK(starstruck_update_state_encode(&s, sim.copy[0]) == STARSTRUCK_UPDATE_OK);
    memset(sim.copy[1], 0, sizeof(sim.copy[1]));
    sim.newest = 0;
    sim.disk_release[A] = release;
    sim.disk_works[A] = 1;
    sim.disk_complete[A] = 1;

    for (step = 0; step < 200000u; ++step) {
        if (rnd(&sim, 6) == 0)
            sim_update(&sim, ++release);
        else if (rnd(&sim, 25) == 0)
            sim_owner_rollback(&sim);
        else
            sim_boot(&sim);
    }
    (void)printf("simulation: %u boots, %u updates, %u kept, %u rolled back, %u power cuts, "
                 "%u roll backs asked, %u done\n",
                 sim.boots, (unsigned int)(release - 1), sim.updates_kept,
                 sim.rollbacks, sim.power_cuts, sim.owner_rollbacks, sim.rollbacks_done);
    CHECK(sim.updates_kept > 1000u);
    CHECK(sim.rollbacks > 1000u);
    CHECK(sim.rollbacks_done > 100u);
}

int main(void)
{
    test_initial();
    test_successful_update();
    test_same_svn_keeps_old_release_as_fallback();
    test_failed_update_rolls_back();
    test_attempt_limits();
    test_updater_rules();
    test_cancel();
    test_owner_rollback();
    test_rollback_that_no_longer_starts();
    test_rollback_refusals();
    test_cancel_rollback_keeps_release();
    test_rollback_events_round_trip();
    test_invalid_states();
    test_encoding();
    test_load();
    test_simulation();

    if (failures != 0u) {
        (void)fprintf(stderr, "%u of %u update slot checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("Update slot tests passed (%u checks)\n", checks);
    return 0;
}
