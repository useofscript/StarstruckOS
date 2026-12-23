#ifndef STARSTRUCK_X86_64_USER_DATA_H
#define STARSTRUCK_X86_64_USER_DATA_H

#include <stddef.h>
#include <stdint.h>
#include "vfs.h"

/*
 * The desktop's saved state: everything in Files (which is also where
 * Notepad keeps its notes) and the Settings choices, packed into one block
 * of bytes that the storage layer saves as one file on the user data disk
 * (docs/architecture/storage.md, "User data store"). One block means one
 * crash-safe commit for everything.
 *
 * Layout (little endian):
 *   header, 16 bytes: "SSUD", u16 version (1), u16 zero,
 *                     u32 body length, u32 CRC-32 of the body
 *   body: sections, each u8 tag, u8 zero, u16 length, then `length` bytes.
 *         Unknown tags are skipped, so later versions can add sections.
 *   tag 1, files: u16 count, then per item
 *         u16 parent (0 = the root folder, n = the n-th item listed here,
 *                     always listed before its children),
 *         u8 type (1 folder, 2 file), u8 name length, u16 size,
 *         the name, then `size` bytes of contents (files only).
 *   tag 2, settings: u8 count, `count` privacy switches (0 or 1),
 *         u8 days the local diagnostic history is kept.
 *   tag 3, setup state (only written once a record was saved): u8 which
 *         slots hold a record (bit 0 slot A, bit 1 slot B), then 64 bytes:
 *         slot A's 32-byte record, then slot B's (zeros for an empty slot).
 *         The records are Security and recovery's setup-state record
 *         (rust/kernel/src/setup_state.rs) and are kept byte for byte;
 *         that code checks them, not this one.
 *   tag 4, account (only written once a name was saved): u8 user name
 *         length (1 to 32), u8 display name length (0 to 255), the user
 *         name, then the display name. No control bytes. Never a password.
 *   tag 5, file facts (Fyxa WRAITH's facts for each item, see vfs.h):
 *         u32 the next item id, u16 count (equal to the files section's),
 *         then per item, in the files section's order: u8 flags (bit 0
 *         "from outside"; files only), u32 id (not 0, below the next id,
 *         all different), u32 change counter (0 for folders). A save with
 *         a files section and no facts section is from before facts
 *         existed: its items get new ids and no marks. A facts section that
 *         does not match the files is refused with the rest of the save, so
 *         a mark is never dropped quietly.
 *
 * Decoding checks everything (lengths, checksum, names, sizes, that each
 * parent is an earlier folder, no two items with one name in a folder)
 * before it changes anything, so a damaged save is refused whole and the
 * desktop starts with its defaults instead.
 */

/* Largest saved state the storage layer keeps (USER_DATA_MAX in Rust). */
#define STARSTRUCK_USER_DATA_MAX 32768U
#define STARSTRUCK_USER_DATA_VERSION 1U
#define STARSTRUCK_USER_DATA_HEADER_SIZE 16U
#define STARSTRUCK_USER_DATA_PRIVACY_MAX 16U
#define STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE 32U
#define STARSTRUCK_USER_DATA_SETUP_SLOTS 2U
#define STARSTRUCK_USER_DATA_USER_NAME_MAX 32U
#define STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX 255U

/* Everything saved besides Files: Settings choices, setup state, account. */
struct starstruck_user_settings {
    uint8_t privacy_count;
    uint8_t privacy[STARSTRUCK_USER_DATA_PRIVACY_MAX];
    uint8_t diagnostic_history_days;
    /* Bit 0: setup_record[0] (slot A) holds a record; bit 1: slot B. */
    uint8_t setup_slots;
    uint8_t setup_record[STARSTRUCK_USER_DATA_SETUP_SLOTS][STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
    /* No account name saved while user_name_length is 0. Not terminated. */
    uint8_t user_name_length;
    uint8_t display_name_length;
    char user_name[STARSTRUCK_USER_DATA_USER_NAME_MAX];
    char display_name[STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX];
};

/* 1 if `name` (`length` bytes) can be saved as an account name. */
int starstruck_user_data_valid_account_text(const char *name, size_t length);

/*
 * Pack `fs` and `settings` into `out`. Returns the length, or 0 if it
 * does not fit `capacity` or the input is not valid.
 */
size_t starstruck_user_data_encode(
    const struct starstruck_vfs *fs,
    const struct starstruck_user_settings *settings,
    uint8_t *out,
    size_t capacity);

/*
 * Check `data` and, only if all of it is valid, replace the contents of
 * `fs` with the saved files and overwrite the saved fields of `settings`
 * (switches past the saved count keep the caller's values). Returns 1 on
 * success, 0 (with `fs` and `settings` unchanged) otherwise. A save with no
 * setup-state or account section leaves those fields as the caller set them.
 */
int starstruck_user_data_decode(
    const uint8_t *data,
    size_t length,
    struct starstruck_vfs *fs,
    struct starstruck_user_settings *settings);

/* CRC-32 (IEEE, as zlib), computed without a table to keep RAM small. */
uint32_t starstruck_user_data_crc32(const uint8_t *data, size_t length);

#endif
