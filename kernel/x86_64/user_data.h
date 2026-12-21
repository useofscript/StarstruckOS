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

/* The Settings choices that are saved. */
struct starstruck_user_settings {
    uint8_t privacy_count;
    uint8_t privacy[STARSTRUCK_USER_DATA_PRIVACY_MAX];
    uint8_t diagnostic_history_days;
};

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
 * success, 0 (with `fs` and `settings` unchanged) otherwise.
 */
int starstruck_user_data_decode(
    const uint8_t *data,
    size_t length,
    struct starstruck_vfs *fs,
    struct starstruck_user_settings *settings);

/* CRC-32 (IEEE, as zlib), computed without a table to keep RAM small. */
uint32_t starstruck_user_data_crc32(const uint8_t *data, size_t length);

#endif
