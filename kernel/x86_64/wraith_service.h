#ifndef STARSTRUCK_X64_WRAITH_SERVICE_H
#define STARSTRUCK_X64_WRAITH_SERVICE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The Fyxa WRAITH service's first jobs, run from the desktop task
 * (kernel.c, wraith_service_start / wraith_service_poll):
 *
 *  - Check downloads: each Downloads notice from Storage (wraith_store.h)
 *    is read and checked by rust/kernel/src/wraith_service.rs; a sure
 *    malware match is moved into Storage's quarantine with WRAITH's
 *    record. Other findings are left in place and reported.
 *  - The owner's protection settings (Settings > Protection) are kept in
 *    WRAITH's store, list STARSTRUCK_WRAITH_LIST_SETTINGS, and loaded at
 *    start. A missing or damaged record means every protection on.
 *  - Live mode writes nothing: no settings save, nothing moved.
 *
 * Rules: docs/security/WRAITH_PROTECTIONS.md; definitions: the built-in
 * test definitions (rust/wraith/src/builtin.rs) until Storage keeps a
 * saved copy of a real definitions file.
 */

#define STARSTRUCK_WRAITH_SERVICE_STORAGE_BYTES (9U * 1024U)
#define STARSTRUCK_WRAITH_SETTINGS_RECORD_BYTES 16U
#define STARSTRUCK_WRAITH_QUARANTINE_RECORD_BYTES 512U

/* What starstruck_wraith_check_new_file says to do. */
#define STARSTRUCK_WRAITH_NEW_FILE_NOT_SCANNED 0U
#define STARSTRUCK_WRAITH_NEW_FILE_CLEAN 1U
#define STARSTRUCK_WRAITH_NEW_FILE_QUARANTINE 2U
#define STARSTRUCK_WRAITH_NEW_FILE_ASK_MALWARE 3U
#define STARSTRUCK_WRAITH_NEW_FILE_ASK_UNWANTED 4U
#define STARSTRUCK_WRAITH_NEW_FILE_COULD_NOT_CHECK 5U
#define STARSTRUCK_WRAITH_NEW_FILE_BAD_ARGUMENT 6U

/* starstruck_wraith_page_load_record results. */
#define STARSTRUCK_WRAITH_RECORD_LOADED 0U
#define STARSTRUCK_WRAITH_RECORD_MISSING 1U
#define STARSTRUCK_WRAITH_RECORD_DAMAGED 2U

/* 1 on success. `storage`: STARSTRUCK_WRAITH_SERVICE_STORAGE_BYTES, 8-aligned. */
uint32_t starstruck_wraith_service_init(uint8_t *storage);

/*
 * Check a file that just arrived. `page` is the Protection page's storage
 * (the owner's settings); `now` seconds since boot; `quarantined_at`
 * seconds since 1970 or 0. On QUARANTINE, 512 bytes go to `record`; on any
 * detection its name goes to `detection` (zero-terminated, cut to fit).
 */
uint32_t starstruck_wraith_check_new_file(uint8_t *service, uint8_t *page, uint64_t now,
    const uint8_t *bytes, size_t length, const char *path, uint64_t quarantined_at,
    uint32_t owner_uid, uint8_t *record, char *detection, size_t detection_capacity);

/* The settings' 16-byte stored record; returns its length or 0. */
size_t starstruck_wraith_page_record(uint8_t *page, uint8_t *out, size_t capacity);
/* Replace the settings with a stored record (length 0: missing). */
uint32_t starstruck_wraith_page_load_record(uint8_t *page, const uint8_t *bytes, size_t length);

#endif
