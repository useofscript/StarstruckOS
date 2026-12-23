#ifndef STARSTRUCK_X64_WRAITH_HOOKS_H
#define STARSTRUCK_X64_WRAITH_HOOKS_H

#include <stddef.h>
#include <stdint.h>

/*
 * Wire format between the kernel and the Fyxa WRAITH service, and the
 * kernel's rules for when no answer comes. The format and the rules live in
 * Rust (rust/kernel/src/wraith_hooks.rs); see
 * docs/architecture/wraith-hooks.md.
 */

#define STARSTRUCK_WRAITH_EVENT_SIZE 64U
#define STARSTRUCK_WRAITH_ANSWER_SIZE 16U
/* Longest the kernel waits for an answer: 2 s, 200 ticks of the 100 Hz timer. */
#define STARSTRUCK_WRAITH_ANSWER_TIMEOUT_MS 2000U
#define STARSTRUCK_WRAITH_ANSWER_TIMEOUT_TICKS 200U

/* Event kinds: questions (1, 2) wait for an answer; notices (3-5) do not. */
#define STARSTRUCK_WRAITH_EVENT_LAUNCH 1U
#define STARSTRUCK_WRAITH_EVENT_GUARDED 2U
#define STARSTRUCK_WRAITH_EVENT_FILE_CHANGE 3U
#define STARSTRUCK_WRAITH_EVENT_HIDING 4U
#define STARSTRUCK_WRAITH_EVENT_DROPPED 5U

/* Where a program file came from (0: Storage could not say). */
#define STARSTRUCK_WRAITH_ORIGIN_UNKNOWN 0U
#define STARSTRUCK_WRAITH_ORIGIN_BASE_SYSTEM 1U
#define STARSTRUCK_WRAITH_ORIGIN_SIGNED_PACKAGE 2U
#define STARSTRUCK_WRAITH_ORIGIN_LOCAL_BUILD 3U
#define STARSTRUCK_WRAITH_ORIGIN_FROM_OUTSIDE 4U

/* Guarded actions. */
#define STARSTRUCK_WRAITH_GUARD_PROTECTED_AREA_WRITE 1U
#define STARSTRUCK_WRAITH_GUARD_STARTUP_ENTRY 2U
#define STARSTRUCK_WRAITH_GUARD_RECOVERY_POINT_DELETE 3U
#define STARSTRUCK_WRAITH_GUARD_OTHER_PROCESS_MEMORY 4U
#define STARSTRUCK_WRAITH_GUARD_DEBUGGER_ATTACH 5U

/* File changes and their flags. */
#define STARSTRUCK_WRAITH_FILE_OVERWRITE 1U
#define STARSTRUCK_WRAITH_FILE_RENAME 2U
#define STARSTRUCK_WRAITH_FILE_DELETE 3U
#define STARSTRUCK_WRAITH_FILE_CREATE 4U
#define STARSTRUCK_WRAITH_FILE_OWNERS 0x1U
#define STARSTRUCK_WRAITH_FILE_EXTENSION_CHANGED 0x2U
#define STARSTRUCK_WRAITH_FILE_SCRAMBLED 0x4U

/* Answers. */
#define STARSTRUCK_WRAITH_ANSWER_NONE 0U
#define STARSTRUCK_WRAITH_ANSWER_ALLOW 1U
#define STARSTRUCK_WRAITH_ANSWER_BLOCK 2U

/* Each writes one 64-byte record to out; 0, or -22 for a bad argument. */
int32_t starstruck_rust_wraith_encode_launch(uint8_t *out, uint32_t sequence,
    uint32_t pid, uint64_t at_ms, uint8_t origin, uint32_t parent_pid,
    uint64_t file_id, uint64_t change_counter, uint64_t image_size);
int32_t starstruck_rust_wraith_encode_guarded(uint8_t *out, uint32_t sequence,
    uint32_t pid, uint64_t at_ms, uint8_t action, uint32_t target_pid,
    uint16_t target_class);
/* kind 3 (a = change, b = flags), 4 (a = sign) or 5 (count). */
int32_t starstruck_rust_wraith_encode_notice(uint8_t *out, uint16_t kind,
    uint32_t pid, uint64_t at_ms, uint8_t a, uint8_t b, uint32_t count);

/* ALLOW or BLOCK with the answer's sequence, or NONE for a malformed record. */
uint8_t starstruck_rust_wraith_decode_answer(const uint8_t *bytes,
    size_t length, uint32_t *sequence_out);

/*
 * What happens to a program start with no answer: ALLOW before any WRAITH
 * service has registered since boot (armed 0); once armed, ALLOW only for
 * the base system and signed packages, BLOCK otherwise (WRAITH.md 3.2).
 */
uint8_t starstruck_rust_wraith_launch_without_answer(uint8_t origin, uint8_t armed);

#endif
