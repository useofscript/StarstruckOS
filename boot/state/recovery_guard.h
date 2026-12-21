#ifndef STARSTRUCK_RECOVERY_GUARD_H
#define STARSTRUCK_RECOVERY_GUARD_H

#include <stddef.h>
#include <stdint.h>

/*
 * Recovery loop guard (docs/security/RECOVERY_GUARD.md).
 *
 * Fyxa Sentinel recovery must never trap the machine in a restart loop
 * (docs/architecture/fyxa-sentinel.md section 3). This module holds a small
 * protected record that counts:
 *
 *   - recovery starts that never reached Sentinel's own "recovery is up"
 *     point (a crashing recovery image), and
 *   - trips into recovery after a failed boot since the last healthy start
 *     of the normal system (a repair that does not stick).
 *
 * The loader asks starstruck_recovery_guard_decide() which recovery image to
 * start, writes the returned record (and flushes it) BEFORE starting it, and
 * starts nothing automatically if that write fails. After two failed starts
 * of the main recovery image it tries the known-good fallback image twice;
 * after that it stops on a screen that asks for a recovery USB stick and
 * never restarts by itself.
 *
 * Pure logic: no I/O, no allocation, no C library. Little-endian record,
 * two copies (A/B) selected by sequence number like the other boot records.
 */

#define STARSTRUCK_RECOVERY_GUARD_MAGIC 0x47525353u /* "SSRG" in file order */
#define STARSTRUCK_RECOVERY_GUARD_VERSION 1u
#define STARSTRUCK_RECOVERY_GUARD_SIZE 32u

/* Failed starts allowed per image before moving on. */
#define STARSTRUCK_RECOVERY_GUARD_MAIN_TRIES 2u
#define STARSTRUCK_RECOVERY_GUARD_FALLBACK_TRIES 2u
/* Trips into recovery after a failed boot, since the last healthy normal
 * start, before Sentinel stops repairing on its own. */
#define STARSTRUCK_RECOVERY_GUARD_CYCLE_LIMIT 3u

enum starstruck_recovery_guard_result {
    STARSTRUCK_RECOVERY_GUARD_OK = 0,
    STARSTRUCK_RECOVERY_GUARD_ERR_ARGUMENT = 1,
    STARSTRUCK_RECOVERY_GUARD_ERR_SIZE = 2,
    STARSTRUCK_RECOVERY_GUARD_ERR_MAGIC = 3,
    STARSTRUCK_RECOVERY_GUARD_ERR_VERSION = 4,
    STARSTRUCK_RECOVERY_GUARD_ERR_RESERVED = 5,
    STARSTRUCK_RECOVERY_GUARD_ERR_CHECKSUM = 6,
    STARSTRUCK_RECOVERY_GUARD_ERR_VALUE = 7,
    STARSTRUCK_RECOVERY_GUARD_ERR_NO_COPY = 8
};

/* Why recovery is being started. */
enum starstruck_recovery_guard_reason {
    /* The owner picked recovery in the boot menu. */
    STARSTRUCK_RECOVERY_GUARD_REASON_OWNER = 1,
    /* The normal system failed to start (failed trial, panic, watchdog,
     * no bootable slot). */
    STARSTRUCK_RECOVERY_GUARD_REASON_FAILED_BOOT = 2
};

/* What the loader starts. */
enum starstruck_recovery_guard_image {
    STARSTRUCK_RECOVERY_GUARD_IMAGE_MAIN = 0,
    STARSTRUCK_RECOVERY_GUARD_IMAGE_FALLBACK = 1,
    /* Start nothing. Show "Recovery could not start. Use a StarstruckOS
     * recovery USB stick." and wait for the owner; never restart alone. */
    STARSTRUCK_RECOVERY_GUARD_IMAGE_STOP = 2
};

struct starstruck_recovery_guard_state {
    uint64_t sequence;
    /* Recovery starts in a row that did not reach "recovery is up". */
    uint8_t failed_starts;
    /* Trips into recovery after a failed boot since the last healthy
     * normal start. */
    uint8_t cycles;
    /* The image the last recovery start used (an IMAGE_* value, never
     * STOP). */
    uint8_t last_image;
};

struct starstruck_recovery_guard_decision {
    enum starstruck_recovery_guard_image image;
    /* Sentinel may run Automatic-level steps without asking. False once a
     * repair has not stuck CYCLE_LIMIT times: Sentinel then explains and
     * asks the owner for every step. */
    int auto_repairs_allowed;
    /* Write this record (and flush it) before starting the image. Equal to
     * the input state when image is STOP. */
    struct starstruck_recovery_guard_state next;
};

/* The state for a machine with no record yet (sequence 0, counters 0). */
void starstruck_recovery_guard_initial(struct starstruck_recovery_guard_state *out);

/* Check and read one stored copy. */
enum starstruck_recovery_guard_result starstruck_recovery_guard_parse(
    const uint8_t *data, size_t size, struct starstruck_recovery_guard_state *out);

/*
 * Pick the newer valid copy of A and B. Returns ERR_NO_COPY when neither is
 * valid; the loader then treats the guard as tripped (it shows the boot
 * menu instead of starting recovery by itself) until the owner chooses.
 */
enum starstruck_recovery_guard_result starstruck_recovery_guard_select(
    const uint8_t *copy_a, size_t size_a, const uint8_t *copy_b, size_t size_b,
    struct starstruck_recovery_guard_state *out);

/* Write a state in wire form (STARSTRUCK_RECOVERY_GUARD_SIZE bytes). */
enum starstruck_recovery_guard_result starstruck_recovery_guard_write(
    const struct starstruck_recovery_guard_state *state, uint8_t *out, size_t out_size);

/* Decide which recovery image to start. fallback_available: a verified
 * known-good fallback recovery image exists. */
enum starstruck_recovery_guard_result starstruck_recovery_guard_decide(
    const struct starstruck_recovery_guard_state *state,
    enum starstruck_recovery_guard_reason reason, int fallback_available,
    struct starstruck_recovery_guard_decision *out);

/* Sentinel reached "recovery is up": its screen shows and its journal
 * reads. Clears failed_starts; cycles stay. */
enum starstruck_recovery_guard_result starstruck_recovery_guard_recovery_up(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out);

/* The normal system reached its health checkpoint. Clears both counters. */
enum starstruck_recovery_guard_result starstruck_recovery_guard_system_healthy(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out);

/* The owner chose "Try recovery again" in the boot menu after a STOP.
 * Clears failed_starts; cycles stay, so Sentinel still asks before each
 * repair. */
enum starstruck_recovery_guard_result starstruck_recovery_guard_owner_retry(
    const struct starstruck_recovery_guard_state *state,
    struct starstruck_recovery_guard_state *out);

#endif
