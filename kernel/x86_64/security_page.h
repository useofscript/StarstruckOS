#ifndef STARSTRUCK_X86_64_SECURITY_PAGE_H
#define STARSTRUCK_X86_64_SECURITY_PAGE_H

#include <stdint.h>
#include "renderer2d.h"
#include "security_source.h"

/*
 * Settings > Security (docs/architecture/builtin-apps.md 2.4). Drawn into
 * the Settings content area at (x, y), width x height. Coordinates below are
 * relative to that area.
 *
 * Five rows, each a coloured dot, a name, a one-word state and one plain
 * line: Secure Boot, the startup files check, recovery (Fyxa Sentinel), the
 * last problem recorded, and the virus and threat check. Under them, a card
 * for recovery points with "MAKE ONE" and "OPEN RECOVERY" (asks once first).
 *
 * It only shows what the security backend says and sends the owner's presses
 * back; it never touches firmware, slots, records or Sentinel itself.
 */

#define STARSTRUCK_SECURITY_PAGE_ROW_Y 44
#define STARSTRUCK_SECURITY_PAGE_ROW_STEP 26
#define STARSTRUCK_SECURITY_PAGE_ROW_HEIGHT 24U
#define STARSTRUCK_SECURITY_PAGE_RECOVERY_Y 178
#define STARSTRUCK_SECURITY_PAGE_RECOVERY_HEIGHT 52U
#define STARSTRUCK_SECURITY_PAGE_FOOTER_Y 238
#define STARSTRUCK_SECURITY_PAGE_BUTTON_HEIGHT 20U
/* "OPEN RECOVERY" and "MAKE ONE" share one width so they line up. */
#define STARSTRUCK_SECURITY_PAGE_BUTTON_WIDTH 98U
#define STARSTRUCK_SECURITY_PAGE_MIN_WIDTH 300U
#define STARSTRUCK_SECURITY_PAGE_MIN_HEIGHT 232U

/* The rows, top to bottom. */
enum starstruck_security_page_row {
    STARSTRUCK_SECURITY_PAGE_SECURE_BOOT = 0,
    STARSTRUCK_SECURITY_PAGE_BOOT_CHECK,
    STARSTRUCK_SECURITY_PAGE_RECOVERY,
    STARSTRUCK_SECURITY_PAGE_LAST_PROBLEM,
    STARSTRUCK_SECURITY_PAGE_THREAT_CHECK,
    STARSTRUCK_SECURITY_PAGE_ROWS
};

/* How a row's state reads: decides the dot and word colour. */
enum starstruck_security_page_tone {
    STARSTRUCK_SECURITY_PAGE_TONE_UNKNOWN = 0,
    STARSTRUCK_SECURITY_PAGE_TONE_GOOD,
    STARSTRUCK_SECURITY_PAGE_TONE_WARN,
    STARSTRUCK_SECURITY_PAGE_TONE_BAD
};

/* The two buttons in the recovery card. */
enum starstruck_security_page_button {
    STARSTRUCK_SECURITY_PAGE_MAKE_POINT = 0,
    STARSTRUCK_SECURITY_PAGE_OPEN_RECOVERY,
    STARSTRUCK_SECURITY_PAGE_BUTTONS
};

enum starstruck_security_page_result {
    STARSTRUCK_SECURITY_PAGE_RESULT_NONE = 0,
    STARSTRUCK_SECURITY_PAGE_RESULT_DONE,
    STARSTRUCK_SECURITY_PAGE_RESULT_ERROR
};

struct starstruck_security_page {
    struct starstruck_security_view view;
    uint8_t have_view;
    uint8_t result;
    /* An enum starstruck_security_error, when result is ERROR. */
    uint8_t error;
    /* Open recovery was pressed once and waits for Confirm. */
    uint8_t recovery_armed;
};

void starstruck_security_page_init(struct starstruck_security_page *page);

/* Read the backend again (when the page is shown and after each press). */
void starstruck_security_page_refresh(struct starstruck_security_page *page,
                                      const struct starstruck_security_backend *backend);

void starstruck_security_page_draw(struct starstruck_renderer2d *renderer,
                                   int32_t x, int32_t y,
                                   uint32_t width, uint32_t height,
                                   const struct starstruck_security_page *page);

/* A left click at (x, y) in the area. Returns 1 when the page must redraw. */
int starstruck_security_page_click(struct starstruck_security_page *page,
                                   const struct starstruck_security_backend *backend,
                                   uint32_t width, uint32_t height,
                                   int32_t x, int32_t y);

/* The tone of one row for the current view (UNKNOWN without a view). */
uint32_t starstruck_security_page_tone(const struct starstruck_security_page *page,
                                       uint32_t row);
/* Where a row and a recovery-card button sit. */
int starstruck_security_page_row_rect(uint32_t width, uint32_t height, uint32_t row,
                                      int32_t *x, int32_t *y, uint32_t *row_width);
int starstruck_security_page_button_rect(const struct starstruck_security_page *page,
                                         uint32_t width, uint32_t height,
                                         uint32_t button, int32_t *x, int32_t *y,
                                         uint32_t *button_width);
/* Open recovery is offered only while Sentinel reports READY. */
int starstruck_security_page_recovery_usable(const struct starstruck_security_page *page);

#endif
