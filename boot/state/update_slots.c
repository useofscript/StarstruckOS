#include "update_slots.h"

#include "boot_state.h"

#define SEQUENCE_HALF_RANGE (UINT64_C(1) << 63)

static void clear_bytes(void *data, size_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)data;
    size_t i;

    for (i = 0; i < size; ++i)
        bytes[i] = 0u;
}

static void copy_state(struct starstruck_update_state *to,
                       const struct starstruck_update_state *from)
{
    *to = *from;
}

static int slot_index_ok(uint8_t slot)
{
    return slot == STARSTRUCK_UPDATE_SLOT_A || slot == STARSTRUCK_UPDATE_SLOT_B;
}

static uint8_t other_slot(uint8_t slot)
{
    return slot == STARSTRUCK_UPDATE_SLOT_A ? STARSTRUCK_UPDATE_SLOT_B
                                            : STARSTRUCK_UPDATE_SLOT_A;
}

int starstruck_update_state_valid(const struct starstruck_update_state *state)
{
    unsigned int i;

    if (state == NULL)
        return 0;
    if (!slot_index_ok(state->default_slot))
        return 0;
    if (state->max_trial_attempts < 1u ||
        state->max_trial_attempts > STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS)
        return 0;
    if (state->trial_attempts > state->max_trial_attempts)
        return 0;
    if (state->last_event > STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE)
        return 0;
    for (i = 0; i < 2u; ++i) {
        if ((state->slot_flags[i] & ~STARSTRUCK_UPDATE_SLOT_KNOWN_FLAGS) != 0u)
            return 0;
        /* An empty slot carries no release details. */
        if ((state->slot_flags[i] & STARSTRUCK_UPDATE_SLOT_VALID) == 0u &&
            (state->slot_flags[i] != 0u || state->slot_svn[i] != 0u ||
             state->slot_release_id[i] != 0u))
            return 0;
    }
    if (state->trial_slot == STARSTRUCK_UPDATE_NO_SLOT) {
        if (state->trial_attempts != 0u)
            return 0;
    } else {
        if (!slot_index_ok(state->trial_slot) ||
            state->trial_slot == state->default_slot)
            return 0;
        if (state->slot_flags[state->trial_slot] != STARSTRUCK_UPDATE_SLOT_VALID)
            return 0;
        if (state->slot_svn[state->trial_slot] < state->minimum_svn)
            return 0;
    }
    return 1;
}

int starstruck_update_slot_bootable(const struct starstruck_update_state *state,
                                    uint8_t slot)
{
    if (state == NULL || !slot_index_ok(slot))
        return 0;
    return state->slot_flags[slot] == STARSTRUCK_UPDATE_SLOT_VALID &&
           state->slot_svn[slot] >= state->minimum_svn;
}

int starstruck_update_initial(uint32_t svn, uint64_t release_id,
                              struct starstruck_update_state *out)
{
    if (out == NULL)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    clear_bytes(out, sizeof(*out));
    out->sequence = 1u;
    out->default_slot = STARSTRUCK_UPDATE_SLOT_A;
    out->trial_slot = STARSTRUCK_UPDATE_NO_SLOT;
    out->max_trial_attempts = STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS;
    out->last_event = STARSTRUCK_UPDATE_EVENT_INSTALLED;
    out->minimum_svn = svn;
    out->slot_svn[STARSTRUCK_UPDATE_SLOT_A] = svn;
    out->slot_flags[STARSTRUCK_UPDATE_SLOT_A] = STARSTRUCK_UPDATE_SLOT_VALID;
    out->slot_release_id[STARSTRUCK_UPDATE_SLOT_A] = release_id;
    return STARSTRUCK_UPDATE_OK;
}

/* ---- encoding ---------------------------------------------------------- */

static void put16(uint8_t *p, uint16_t v)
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

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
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

/*
 * Layout (little-endian):
 *   0 magic u32, 4 version u16, 6 size u16, 8 sequence u64,
 *  16 default_slot u8, 17 trial_slot u8, 18 trial_attempts u8,
 *  19 max_trial_attempts u8, 20 last_event u32, 24 minimum_svn u32,
 *  28 slot_svn[2] u32, 36 slot_flags[2] u32, 44 slot_release_id[2] u64,
 *  60 crc32 of bytes 0..59.
 */
#define OFF_CRC 60u

int starstruck_update_state_encode(const struct starstruck_update_state *state,
                                   uint8_t out[STARSTRUCK_UPDATE_STATE_SIZE])
{
    if (out == NULL)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    clear_bytes(out, STARSTRUCK_UPDATE_STATE_SIZE);
    put32(out + 0, STARSTRUCK_UPDATE_STATE_MAGIC);
    put16(out + 4, STARSTRUCK_UPDATE_STATE_VERSION);
    put16(out + 6, STARSTRUCK_UPDATE_STATE_SIZE);
    put64(out + 8, state->sequence);
    out[16] = state->default_slot;
    out[17] = state->trial_slot;
    out[18] = state->trial_attempts;
    out[19] = state->max_trial_attempts;
    put32(out + 20, state->last_event);
    put32(out + 24, state->minimum_svn);
    put32(out + 28, state->slot_svn[0]);
    put32(out + 32, state->slot_svn[1]);
    put32(out + 36, state->slot_flags[0]);
    put32(out + 40, state->slot_flags[1]);
    put64(out + 44, state->slot_release_id[0]);
    put64(out + 52, state->slot_release_id[1]);
    put32(out + OFF_CRC, starstruck_boot_state_crc32(out, OFF_CRC));
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_state_decode(const uint8_t *data, size_t size,
                                   struct starstruck_update_state *out)
{
    struct starstruck_update_state state;

    if (out == NULL)
        return 0;
    clear_bytes(out, sizeof(*out));
    if (data == NULL || size < STARSTRUCK_UPDATE_STATE_SIZE)
        return 0;
    if (get32(data) != STARSTRUCK_UPDATE_STATE_MAGIC ||
        get16(data + 4) != STARSTRUCK_UPDATE_STATE_VERSION ||
        get16(data + 6) != STARSTRUCK_UPDATE_STATE_SIZE)
        return 0;
    if (get32(data + OFF_CRC) != starstruck_boot_state_crc32(data, OFF_CRC))
        return 0;

    clear_bytes(&state, sizeof(state));
    state.sequence = get64(data + 8);
    state.default_slot = data[16];
    state.trial_slot = data[17];
    state.trial_attempts = data[18];
    state.max_trial_attempts = data[19];
    state.last_event = get32(data + 20);
    state.minimum_svn = get32(data + 24);
    state.slot_svn[0] = get32(data + 28);
    state.slot_svn[1] = get32(data + 32);
    state.slot_flags[0] = get32(data + 36);
    state.slot_flags[1] = get32(data + 40);
    state.slot_release_id[0] = get64(data + 44);
    state.slot_release_id[1] = get64(data + 52);
    if (!starstruck_update_state_valid(&state))
        return 0;
    copy_state(out, &state);
    return 1;
}

int starstruck_update_state_load(const uint8_t *copy0, size_t copy0_size,
                                 const uint8_t *copy1, size_t copy1_size,
                                 struct starstruck_update_state *out)
{
    struct starstruck_update_state s0;
    struct starstruck_update_state s1;
    int valid0;
    int valid1;
    uint64_t delta;

    if (out == NULL)
        return -1;
    valid0 = starstruck_update_state_decode(copy0, copy0_size, &s0);
    valid1 = starstruck_update_state_decode(copy1, copy1_size, &s1);
    clear_bytes(out, sizeof(*out));
    if (!valid0 && !valid1)
        return -1;
    if (valid0 && !valid1) {
        copy_state(out, &s0);
        return 0;
    }
    if (!valid0) {
        copy_state(out, &s1);
        return 1;
    }
    delta = s1.sequence - s0.sequence;
    if (delta != 0u && delta < SEQUENCE_HALF_RANGE) {
        copy_state(out, &s1);
        return 1;
    }
    copy_state(out, &s0);
    return 0;
}

/* ---- transitions ------------------------------------------------------- */

static void bump(struct starstruck_update_state *next, uint32_t event)
{
    next->sequence += 1u;
    next->last_event = event;
}

/* Which slot to boot when no trial is involved. */
static void choose_without_trial(const struct starstruck_update_state *state,
                                 uint32_t *kind, uint8_t *slot)
{
    const uint8_t def = state->default_slot;

    if (starstruck_update_slot_bootable(state, def)) {
        *kind = STARSTRUCK_UPDATE_BOOT_DEFAULT;
        *slot = def;
    } else if (starstruck_update_slot_bootable(state, other_slot(def))) {
        *kind = STARSTRUCK_UPDATE_BOOT_FALLBACK;
        *slot = other_slot(def);
    } else {
        *kind = STARSTRUCK_UPDATE_BOOT_RECOVERY;
        *slot = STARSTRUCK_UPDATE_NO_SLOT;
    }
}

int starstruck_update_choose_boot(const struct starstruck_update_state *state,
                                  struct starstruck_update_boot_decision *out)
{
    struct starstruck_update_state local;
    uint32_t kind;
    uint8_t slot;

    if (out == NULL)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    /* out->next_state may be the input itself. */
    if (state != NULL) {
        copy_state(&local, state);
        state = &local;
    }
    clear_bytes(out, sizeof(*out));
    out->slot = STARSTRUCK_UPDATE_NO_SLOT;
    out->slot_if_write_fails = STARSTRUCK_UPDATE_NO_SLOT;
    out->kind = STARSTRUCK_UPDATE_BOOT_RECOVERY;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;

    copy_state(&out->next_state, state);

    if (state->trial_slot != STARSTRUCK_UPDATE_NO_SLOT) {
        if (state->trial_attempts < state->max_trial_attempts) {
            /* Count the attempt before booting it. */
            out->next_state.trial_attempts += 1u;
            bump(&out->next_state, STARSTRUCK_UPDATE_EVENT_TRIAL_STARTED);
            out->kind = STARSTRUCK_UPDATE_BOOT_TRIAL;
            out->slot = state->trial_slot;
            out->write_needed = 1u;
            choose_without_trial(state, &kind, &slot);
            if (slot == state->trial_slot)
                slot = STARSTRUCK_UPDATE_NO_SLOT;
            out->slot_if_write_fails = slot;
            return STARSTRUCK_UPDATE_OK;
        }
        /* Out of attempts: the update failed. Go back. */
        out->next_state.slot_flags[state->trial_slot] |= STARSTRUCK_UPDATE_SLOT_BAD;
        out->next_state.trial_slot = STARSTRUCK_UPDATE_NO_SLOT;
        out->next_state.trial_attempts = 0u;
        bump(&out->next_state, STARSTRUCK_UPDATE_EVENT_TRIAL_ROLLED_BACK);
        choose_without_trial(&out->next_state, &kind, &slot);
        out->kind = kind == STARSTRUCK_UPDATE_BOOT_RECOVERY
                        ? STARSTRUCK_UPDATE_BOOT_RECOVERY
                        : STARSTRUCK_UPDATE_BOOT_ROLLED_BACK;
        out->slot = slot;
        out->write_needed = 1u;
        /* The failed slot is never booted again, written or not. */
        out->slot_if_write_fails = slot;
        return STARSTRUCK_UPDATE_OK;
    }

    choose_without_trial(state, &kind, &slot);
    out->kind = kind;
    out->slot = slot;
    out->slot_if_write_fails = slot;
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_trial_is_rollback(const struct starstruck_update_state *state)
{
    if (!starstruck_update_state_valid(state) ||
        state->trial_slot == STARSTRUCK_UPDATE_NO_SLOT)
        return 0;
    return state->slot_release_id[state->trial_slot] <
           state->slot_release_id[state->default_slot];
}

int starstruck_update_mark_healthy(const struct starstruck_update_state *state,
                                   uint8_t booted_slot,
                                   struct starstruck_update_state *next)
{
    if (next == NULL || !slot_index_ok(booted_slot))
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    copy_state(next, state);
    if (state->trial_slot == STARSTRUCK_UPDATE_NO_SLOT ||
        state->trial_slot != booted_slot || state->trial_attempts == 0u)
        return STARSTRUCK_UPDATE_UNCHANGED;

    {
        const uint32_t event = starstruck_update_trial_is_rollback(state)
                                   ? STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE
                                   : STARSTRUCK_UPDATE_EVENT_TRIAL_HEALTHY;

        next->default_slot = booted_slot;
        next->trial_slot = STARSTRUCK_UPDATE_NO_SLOT;
        next->trial_attempts = 0u;
        if (next->slot_svn[booted_slot] > next->minimum_svn)
            next->minimum_svn = next->slot_svn[booted_slot];
        bump(next, event);
    }
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_clear_slot(const struct starstruck_update_state *state,
                                 uint8_t slot,
                                 struct starstruck_update_state *next)
{
    if (next == NULL || !slot_index_ok(slot))
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    copy_state(next, state);
    if (slot == state->default_slot)
        return STARSTRUCK_UPDATE_ERR_DEFAULT_SLOT;
    if (state->trial_slot == slot) {
        next->trial_slot = STARSTRUCK_UPDATE_NO_SLOT;
        next->trial_attempts = 0u;
    }
    next->slot_flags[slot] = 0u;
    next->slot_svn[slot] = 0u;
    next->slot_release_id[slot] = 0u;
    bump(next, STARSTRUCK_UPDATE_EVENT_SLOT_CLEARED);
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_stage_trial(const struct starstruck_update_state *state,
                                  uint8_t slot, uint32_t svn,
                                  uint64_t release_id, uint8_t max_attempts,
                                  struct starstruck_update_state *next)
{
    if (next == NULL || !slot_index_ok(slot) ||
        max_attempts > STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    copy_state(next, state);
    if (slot == state->default_slot)
        return STARSTRUCK_UPDATE_ERR_DEFAULT_SLOT;
    if (state->slot_flags[slot] != 0u || state->trial_slot != STARSTRUCK_UPDATE_NO_SLOT)
        return STARSTRUCK_UPDATE_ERR_NOT_CLEARED;
    if (svn < state->minimum_svn)
        return STARSTRUCK_UPDATE_ERR_ROLLBACK;

    next->slot_flags[slot] = STARSTRUCK_UPDATE_SLOT_VALID;
    next->slot_svn[slot] = svn;
    next->slot_release_id[slot] = release_id;
    next->trial_slot = slot;
    next->trial_attempts = 0u;
    next->max_trial_attempts = max_attempts == 0u
                                   ? (uint8_t)STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS
                                   : max_attempts;
    bump(next, STARSTRUCK_UPDATE_EVENT_TRIAL_STAGED);
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_stage_rollback(const struct starstruck_update_state *state,
                                     struct starstruck_update_state *next)
{
    uint8_t previous;

    if (next == NULL)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    copy_state(next, state);
    if (state->trial_slot != STARSTRUCK_UPDATE_NO_SLOT)
        return STARSTRUCK_UPDATE_ERR_TRIAL_PENDING;
    previous = other_slot(state->default_slot);
    if ((state->slot_flags[previous] & STARSTRUCK_UPDATE_SLOT_VALID) == 0u)
        return STARSTRUCK_UPDATE_ERR_NO_PREVIOUS;
    if ((state->slot_flags[previous] & STARSTRUCK_UPDATE_SLOT_BAD) != 0u)
        return STARSTRUCK_UPDATE_ERR_PREVIOUS_BAD;
    if (state->slot_svn[previous] < state->minimum_svn)
        return STARSTRUCK_UPDATE_ERR_ROLLBACK;

    next->trial_slot = previous;
    next->trial_attempts = 0u;
    next->max_trial_attempts = (uint8_t)STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS;
    bump(next, STARSTRUCK_UPDATE_EVENT_ROLLBACK_STAGED);
    return STARSTRUCK_UPDATE_OK;
}

int starstruck_update_cancel_trial(const struct starstruck_update_state *state,
                                   struct starstruck_update_state *next)
{
    if (next == NULL)
        return STARSTRUCK_UPDATE_ERR_ARGUMENT;
    if (!starstruck_update_state_valid(state))
        return STARSTRUCK_UPDATE_ERR_STATE;
    copy_state(next, state);
    if (state->trial_slot == STARSTRUCK_UPDATE_NO_SLOT)
        return STARSTRUCK_UPDATE_UNCHANGED;
    /* A new release was never proven, so it is not used as a fallback
     * either. A cancelled roll back keeps its release: it ran well before. */
    if (!starstruck_update_trial_is_rollback(state))
        next->slot_flags[state->trial_slot] |= STARSTRUCK_UPDATE_SLOT_BAD;
    next->trial_slot = STARSTRUCK_UPDATE_NO_SLOT;
    next->trial_attempts = 0u;
    bump(next, STARSTRUCK_UPDATE_EVENT_TRIAL_CANCELLED);
    return STARSTRUCK_UPDATE_OK;
}
