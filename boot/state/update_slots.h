#ifndef STARSTRUCK_UPDATE_SLOTS_H
#define STARSTRUCK_UPDATE_SLOTS_H

#include <stddef.h>
#include <stdint.h>

/*
 * A/B release slots with a trial boot ("try the update, roll back if it
 * fails to start"). See docs/security/UPDATE_SLOTS.md.
 *
 * The system keeps two release slots, A and B. Each holds a whole signed
 * release (boot manifest, kernel, ...). One slot is the default. An update
 * is written into the other slot and then booted as a *trial*. Only when the
 * new release reaches its health checkpoint does it become the default. If
 * it fails to get there within a few attempts, the loader goes back to the
 * previous slot on its own.
 *
 * This module is pure logic. It reads and writes no device, allocates
 * nothing and uses no C library, so the UEFI loader, the updater and tests
 * can all link it. Every change is a function from one state to the next.
 * The storage layer must store the encoded state as two copies and always
 * overwrite the older copy (see starstruck_update_state_load).
 */

#define STARSTRUCK_UPDATE_STATE_MAGIC 0x53555353u /* "SSUS" little-endian */
#define STARSTRUCK_UPDATE_STATE_VERSION 1u
#define STARSTRUCK_UPDATE_STATE_SIZE 64u

#define STARSTRUCK_UPDATE_SLOT_A 0u
#define STARSTRUCK_UPDATE_SLOT_B 1u
#define STARSTRUCK_UPDATE_NO_SLOT 0xFFu

#define STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS 2u
#define STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS 8u

/* Per-slot flags. */
#define STARSTRUCK_UPDATE_SLOT_VALID 0x1u /* holds a complete, verified release */
#define STARSTRUCK_UPDATE_SLOT_BAD 0x2u   /* failed its trial boot */
#define STARSTRUCK_UPDATE_SLOT_KNOWN_FLAGS 0x3u

enum starstruck_update_event {
    STARSTRUCK_UPDATE_EVENT_NONE = 0,
    STARSTRUCK_UPDATE_EVENT_INSTALLED = 1,
    STARSTRUCK_UPDATE_EVENT_SLOT_CLEARED = 2,
    STARSTRUCK_UPDATE_EVENT_TRIAL_STAGED = 3,
    STARSTRUCK_UPDATE_EVENT_TRIAL_STARTED = 4,
    STARSTRUCK_UPDATE_EVENT_TRIAL_HEALTHY = 5,
    STARSTRUCK_UPDATE_EVENT_TRIAL_ROLLED_BACK = 6,
    STARSTRUCK_UPDATE_EVENT_TRIAL_CANCELLED = 7,
    STARSTRUCK_UPDATE_EVENT_ROLLBACK_STAGED = 8, /* owner asked to go back */
    STARSTRUCK_UPDATE_EVENT_ROLLBACK_DONE = 9    /* older release proved healthy */
};

struct starstruck_update_state {
    uint64_t sequence;           /* +1 on every change */
    uint8_t default_slot;        /* A or B */
    uint8_t trial_slot;          /* A, B or STARSTRUCK_UPDATE_NO_SLOT */
    uint8_t trial_attempts;      /* trial boots already started */
    uint8_t max_trial_attempts;  /* 1..STARSTRUCK_UPDATE_MAX_TRIAL_ATTEMPTS */
    uint32_t last_event;         /* enum starstruck_update_event */
    uint32_t minimum_svn;        /* anti-rollback floor */
    uint32_t slot_svn[2];
    uint32_t slot_flags[2];
    uint64_t slot_release_id[2];
};

enum starstruck_update_result {
    STARSTRUCK_UPDATE_OK = 0,
    STARSTRUCK_UPDATE_UNCHANGED = 1,      /* nothing to write */
    STARSTRUCK_UPDATE_ERR_ARGUMENT = 2,
    STARSTRUCK_UPDATE_ERR_STATE = 3,      /* input state is not valid */
    STARSTRUCK_UPDATE_ERR_DEFAULT_SLOT = 4, /* refused: would touch the default slot */
    STARSTRUCK_UPDATE_ERR_NOT_CLEARED = 5,  /* stage_trial without clear_slot first */
    STARSTRUCK_UPDATE_ERR_ROLLBACK = 6,     /* release older than minimum_svn */
    STARSTRUCK_UPDATE_ERR_TRIAL_PENDING = 7, /* finish or cancel the trial first */
    STARSTRUCK_UPDATE_ERR_NO_PREVIOUS = 8,   /* the other slot is empty */
    STARSTRUCK_UPDATE_ERR_PREVIOUS_BAD = 9   /* the other slot failed before */
};

enum starstruck_update_boot_kind {
    STARSTRUCK_UPDATE_BOOT_DEFAULT = 0,     /* the normal release */
    STARSTRUCK_UPDATE_BOOT_TRIAL = 1,       /* trying a new update */
    STARSTRUCK_UPDATE_BOOT_ROLLED_BACK = 2, /* update failed; back on the old release */
    STARSTRUCK_UPDATE_BOOT_FALLBACK = 3,    /* default not bootable; using the other slot */
    STARSTRUCK_UPDATE_BOOT_RECOVERY = 4     /* no bootable slot: start recovery */
};

struct starstruck_update_boot_decision {
    uint32_t kind;              /* enum starstruck_update_boot_kind */
    uint8_t slot;               /* slot to boot, or STARSTRUCK_UPDATE_NO_SLOT */
    uint8_t write_needed;       /* 1: persist next_state before booting */
    uint8_t slot_if_write_fails; /* boot this instead if that write fails */
    uint8_t reserved;
    struct starstruck_update_state next_state;
};

/* Fresh install: slot A holds the release, slot B is empty. */
int starstruck_update_initial(uint32_t svn, uint64_t release_id,
                              struct starstruck_update_state *out);

/* Returns 1 if the state is internally consistent. */
int starstruck_update_state_valid(const struct starstruck_update_state *state);

/* 1 if the slot may be booted: VALID, not BAD, SVN not below the floor. */
int starstruck_update_slot_bootable(const struct starstruck_update_state *state,
                                    uint8_t slot);

/* Fixed little-endian encoding with CRC-32 (same CRC as boot_state.h). */
int starstruck_update_state_encode(const struct starstruck_update_state *state,
                                   uint8_t out[STARSTRUCK_UPDATE_STATE_SIZE]);
int starstruck_update_state_decode(const uint8_t *data, size_t size,
                                   struct starstruck_update_state *out);

/*
 * Reads both stored copies and returns the newer valid one: 0 for copy 0,
 * 1 for copy 1, -1 if neither is valid (*out is then zeroed). The next write
 * must go to the other copy (1 - result), never the one just read, so a
 * power cut during a write always leaves the previous state intact.
 */
int starstruck_update_state_load(const uint8_t *copy0, size_t copy0_size,
                                 const uint8_t *copy1, size_t copy1_size,
                                 struct starstruck_update_state *out);

/*
 * Loader, once per boot. Decides which slot to start. When write_needed is
 * 1 the loader must store next_state first and boot `slot` only if that
 * write succeeded; otherwise it boots slot_if_write_fails, so a trial can
 * never run more often than max_trial_attempts.
 */
int starstruck_update_choose_boot(const struct starstruck_update_state *state,
                                  struct starstruck_update_boot_decision *out);

/*
 * Running system, after the health checkpoint. If the booted slot is the
 * trial, it becomes the default, the trial ends and minimum_svn rises to its
 * SVN. Returns STARSTRUCK_UPDATE_UNCHANGED (nothing to write) otherwise.
 */
int starstruck_update_mark_healthy(const struct starstruck_update_state *state,
                                   uint8_t booted_slot,
                                   struct starstruck_update_state *next);

/*
 * Updater, before it writes anything into a slot: marks the slot empty so a
 * half-written release is never booted. Refuses the default slot.
 */
int starstruck_update_clear_slot(const struct starstruck_update_state *state,
                                 uint8_t slot,
                                 struct starstruck_update_state *next);

/*
 * Updater, after the new release is fully written and re-verified from disk:
 * makes it the trial. The slot must have been cleared first.
 * max_attempts 0 means STARSTRUCK_UPDATE_DEFAULT_TRIAL_ATTEMPTS.
 */
int starstruck_update_stage_trial(const struct starstruck_update_state *state,
                                  uint8_t slot, uint32_t svn,
                                  uint64_t release_id, uint8_t max_attempts,
                                  struct starstruck_update_state *next);

/*
 * Owner pressed "Roll back": go back to the release in the other slot.
 * It is booted as a trial like any update, so if it no longer starts the
 * loader returns to the current release by itself; once it reaches the
 * health checkpoint it becomes the default (event ROLLBACK_DONE). The
 * current release stays in its slot, untouched.
 * Refused while a trial is pending, when the other slot is empty or bad, or
 * when its SVN is below minimum_svn (it has security holes fixed since).
 */
int starstruck_update_stage_rollback(const struct starstruck_update_state *state,
                                     struct starstruck_update_state *next);

/*
 * 1 if the pending trial goes back to an older release (lower release id
 * than the default), which is what stage_rollback creates.
 */
int starstruck_update_trial_is_rollback(const struct starstruck_update_state *state);

/*
 * User or updater gives up on a pending trial; the slot is kept but not
 * tried. A cancelled update is marked bad; a cancelled roll back is not,
 * because that release already ran well before.
 */
int starstruck_update_cancel_trial(const struct starstruck_update_state *state,
                                   struct starstruck_update_state *next);

#endif
