#ifndef STARSTRUCK_X86_64_WRAITH_STORE_H
#define STARSTRUCK_X86_64_WRAITH_STORE_H

#include <stddef.h>
#include <stdint.h>
#include "vfs.h"

/*
 * Fyxa WRAITH's protected store (docs/architecture/storage.md, "WRAITH's
 * protected store"; docs/security/WRAITH.md sections 5.3, 6 and 10).
 *
 * Two parts:
 *
 *  1. The calls WRAITH uses (below, after the format). Only the holder of
 *     the token from starstruck_wraith_store_claim can use them, and the
 *     token is handed out once per boot. The store is a separate file on
 *     the user data disk, /STARSTRUCK/WRAITH.BIN, which Files never lists,
 *     so apps cannot read or change it, and nothing ever runs from it.
 *
 *  2. The file's format, as pure functions over a buffer (host-tested in
 *     kernel/tests/wraith_store_test.c).
 *
 * Format (little endian):
 *   header, 16 bytes: "SSWS", u16 version (1), u16 zero,
 *                     u32 body length, u32 CRC-32 of the body
 *   body: sections, each u8 tag, u8 zero, u16 length, then `length` bytes
 *         that start with a u32 key. At most one section per (tag, key).
 *         Sections with a tag this code does not know are kept unchanged
 *         when the file is rewritten, so later versions can add some.
 *   tag 1, list: key = list number (STARSTRUCK_WRAITH_LIST_*), then the
 *         list's bytes (up to STARSTRUCK_WRAITH_LIST_MAX). The store keeps
 *         the bytes exactly; what they mean is WRAITH's business.
 *   tag 2, quarantined file: key = item number (not 0, below the counter),
 *         then u8 flags (bit 0: the file was from outside), u8 path length
 *         (1 to 127), u16 record length (0 to 512), u16 size (0 to 256),
 *         u32 the file's id in Files, the original path (starts with '/'),
 *         WRAITH's record (rust/wraith/src/quarantine.rs; kept exactly),
 *         then the file's bytes XOR-masked with that module's 16-byte key,
 *         so other scanners and indexers do not trip over them. The mask
 *         is not encryption.
 *   tag 3, counter: key 0, then u32 the next item number (not 0). Present
 *         whenever any item is.
 *
 * A file that fails any check is refused whole; the calls then report
 * STARSTRUCK_WRAITH_STORE_DAMAGED and change nothing on the disk.
 */

#define STARSTRUCK_WRAITH_STORE_HEADER_SIZE 16U
#define STARSTRUCK_WRAITH_STORE_VERSION 1U
#define STARSTRUCK_WRAITH_SECTION_LIST 1U
#define STARSTRUCK_WRAITH_SECTION_QUARANTINE 2U
#define STARSTRUCK_WRAITH_SECTION_COUNTER 3U
/* Largest WRAITH record kept with a quarantined file (quarantine.rs). */
#define STARSTRUCK_WRAITH_RECORD_MAX 512U
#define STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE 0x01U

/* Largest store file; it shares the 20 KiB user data buffer. */
#define STARSTRUCK_WRAITH_STORE_MAX 20480U

/* Lists WRAITH keeps. The numbers are fixed; the contents are WRAITH's. */
#define STARSTRUCK_WRAITH_LIST_ALLOWED 0U  /* allow-list (SHA-256 per entry) */
#define STARSTRUCK_WRAITH_LIST_STATE 1U    /* highest definitions version, other state */
#define STARSTRUCK_WRAITH_LIST_SETTINGS 2U /* the protection settings */
#define STARSTRUCK_WRAITH_LIST_SPARE 3U    /* free for WRAITH's next need */
#define STARSTRUCK_WRAITH_LISTS 4U
/* Largest list, in bytes (128 SHA-256 entries). */
#define STARSTRUCK_WRAITH_LIST_MAX 4096U

/* 1 if `data` is a whole, valid store file. */
int starstruck_wraith_store_check(const uint8_t *data, size_t length);

/* Write an empty store into `out`. Returns its length, or 0. */
size_t starstruck_wraith_store_empty(uint8_t *out, size_t capacity);

/*
 * Find section (`tag`, `key`) in a valid store. On success points `value`
 * at the bytes after the key and sets `value_length`; returns 1. Returns 0
 * if there is no such section.
 */
int starstruck_wraith_store_find(
    const uint8_t *data, size_t length, uint32_t tag, uint32_t key,
    const uint8_t **value, size_t *value_length);

/*
 * Replace section (`tag`, `key`) of the valid store in `data` with `value`,
 * or add it. Other sections keep their order and bytes. Returns the new
 * length, or 0 (with `data` unchanged) if it does not fit `capacity` or an
 * argument is bad.
 */
size_t starstruck_wraith_store_put(
    uint8_t *data, size_t length, size_t capacity, uint32_t tag, uint32_t key,
    const uint8_t *value, size_t value_length);

/*
 * Remove section (`tag`, `key`) from the valid store in `data`. Returns the
 * new length (unchanged if there was no such section), or 0 on a bad
 * argument.
 */
size_t starstruck_wraith_store_remove(
    uint8_t *data, size_t length, uint32_t tag, uint32_t key);

/* XOR-mask (or unmask: it is its own inverse) `length` bytes that start
 * `offset` bytes into a file, with quarantine.rs's key. */
void starstruck_wraith_mask(uint8_t *bytes, size_t length, uint64_t offset);

/* One quarantined file, as found in a valid store. */
struct starstruck_wraith_quarantine_view {
    uint32_t item;
    uint32_t file_id;
    uint8_t flags;
    const uint8_t *path;
    size_t path_length;
    const uint8_t *record;
    size_t record_length;
    /* The file's bytes, still masked. */
    const uint8_t *masked;
    size_t size;
};

/* The next item number the store will give (1 for a store with none). */
uint32_t starstruck_wraith_quarantine_next_item(const uint8_t *data, size_t length);

/*
 * Add a quarantined file to the valid store in `data` as item
 * starstruck_wraith_quarantine_next_item(), masking `content` on the way,
 * and move the counter on. Returns the new length, or 0 (with `data`
 * unchanged) if it does not fit `capacity` or an argument is bad.
 */
size_t starstruck_wraith_quarantine_append(
    uint8_t *data, size_t length, size_t capacity, uint8_t flags, uint32_t file_id,
    const char *path, const uint8_t *record, size_t record_length,
    const uint8_t *content, size_t size);

/* Find item `item`. Returns 1 and fills `view`, or 0. */
int starstruck_wraith_quarantine_find(
    const uint8_t *data, size_t length, uint32_t item,
    struct starstruck_wraith_quarantine_view *view);

/* The `index`-th item (0 first), in the store's order. Returns 1 or 0. */
int starstruck_wraith_quarantine_at(
    const uint8_t *data, size_t length, size_t index,
    struct starstruck_wraith_quarantine_view *view);

/* ---- The calls WRAITH uses (kernel.c; run from the desktop task). ---- */

enum starstruck_wraith_store_result {
    /* Done: saved on the disk, flushed and read back; or found. */
    STARSTRUCK_WRAITH_STORE_OK = 0,
    /* Load: nothing saved under that name. */
    STARSTRUCK_WRAITH_STORE_NOTHING_SAVED = 1,
    /* No user data disk, or saving is off; nothing was written. WRAITH
     * keeps what it needs in its own memory until restart. */
    STARSTRUCK_WRAITH_STORE_NO_DISK = 2,
    /* A bad argument; nothing changed. */
    STARSTRUCK_WRAITH_STORE_INVALID = 3,
    /* Not WRAITH's token (or the store was claimed already). */
    STARSTRUCK_WRAITH_STORE_DENIED = 4,
    /* The store has no room for it; nothing changed. */
    STARSTRUCK_WRAITH_STORE_FULL = 5,
    /* The disk read or write failed; the previous store is kept. */
    STARSTRUCK_WRAITH_STORE_FAILED = 6,
    /* The store file is damaged; it is left as it is and nothing changed. */
    STARSTRUCK_WRAITH_STORE_DAMAGED = 7
};

/*
 * Hand WRAITH the token for every other call. Works once per boot: the
 * first caller gets STARSTRUCK_WRAITH_STORE_OK and a token, every later
 * call gets STARSTRUCK_WRAITH_STORE_DENIED. Meant for WRAITH's start-up
 * code; nothing else may call it, and no system call reaches it.
 */
uint32_t starstruck_wraith_store_claim(uint64_t *token);

/* Save list `list` (0 to 3) as `data` (0 to 4096 bytes), replacing it. */
uint32_t starstruck_wraith_list_save(
    uint64_t token, uint32_t list, const uint8_t *data, size_t length);

/*
 * Copy list `list` into `data`. Sets `*length` to its size; if that is
 * more than `capacity`, copies nothing and returns
 * STARSTRUCK_WRAITH_STORE_INVALID.
 */
uint32_t starstruck_wraith_list_load(
    uint64_t token, uint32_t list, uint8_t *data, size_t capacity, size_t *length);

/*
 * Take the oldest "new file arrived" notice for the Downloads folder (see
 * starstruck_vfs_downloads_next in vfs.h). Returns STARSTRUCK_WRAITH_STORE_OK
 * with `notice` filled, or STARSTRUCK_WRAITH_STORE_NOTHING_SAVED when there
 * is nothing new. A notice with `dropped` above 0 means some were lost
 * while the queue was full: scan the whole folder.
 */
uint32_t starstruck_wraith_downloads_next(uint64_t token, struct starstruck_vfs_notice *notice);

/*
 * Quarantine (docs/security/WRAITH.md section 6). Every call needs the user
 * data disk with saving on (else STARSTRUCK_WRAITH_STORE_NO_DISK) and never
 * deletes anything on its own: a crash between the two saves leaves the
 * file in both places, never in neither.
 */

/* What starstruck_wraith_quarantine_list reports per item. */
struct starstruck_wraith_quarantine_entry {
    uint32_t item;
    /* The file's id in Files when it was quarantined. */
    uint32_t file_id;
    uint16_t size;
    uint16_t record_length;
    uint8_t from_outside;
    /* The original path, ending in a zero byte. */
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
};

/*
 * Move the file at `path` in Files into quarantine with WRAITH's `record`
 * (0 to 512 bytes, kept exactly). The item is saved first; only then is the
 * file taken out of Files and Files saved. Sets `*item`.
 * STARSTRUCK_WRAITH_STORE_FULL: no room; the file stays where it is.
 */
uint32_t starstruck_wraith_quarantine_add(
    uint64_t token, const char *path, const uint8_t *record, size_t record_length,
    uint32_t *item);

/* List items, oldest first. Sets `*count` to how many there are; copies
 * min(count, capacity) entries. */
uint32_t starstruck_wraith_quarantine_list(
    uint64_t token, struct starstruck_wraith_quarantine_entry *entries, size_t capacity,
    size_t *count);

/* Copy item `item`'s record (`*length` set; nothing copied if it does not fit). */
uint32_t starstruck_wraith_quarantine_record(
    uint64_t token, uint32_t item, uint8_t *record, size_t capacity, size_t *length);

/* Copy item `item`'s file bytes, unmasked, for WRAITH to check again. */
uint32_t starstruck_wraith_quarantine_read(
    uint64_t token, uint32_t item, uint8_t *bytes, size_t capacity, size_t *length);

/*
 * Put item `item` back in Files where it was (into /home if its folder is
 * gone; with "~1" to "~9" added to the name if it is taken), keeping its
 * "from outside" mark (it gets a new file id). Files is saved first; only
 * then is the item removed from quarantine. Copies the path it was
 * restored to into `restored` (capacity at least 128). If removing the
 * item fails after Files was saved, returns STARSTRUCK_WRAITH_STORE_FAILED
 * with the file back in Files and still listed in quarantine.
 */
uint32_t starstruck_wraith_quarantine_restore(
    uint64_t token, uint32_t item, char *restored, size_t capacity);

/* Remove item `item` for good (the owner confirmed). */
uint32_t starstruck_wraith_quarantine_delete(uint64_t token, uint32_t item);

#endif
