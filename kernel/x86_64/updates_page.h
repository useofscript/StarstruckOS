#ifndef STARSTRUCK_X86_64_UPDATES_PAGE_H
#define STARSTRUCK_X86_64_UPDATES_PAGE_H

#include <stdint.h>
#include "renderer2d.h"
#include "update_source.h"

/*
 * Settings > Updates (docs/architecture/builtin-apps.md 2.4, behaviour in
 * docs/security/UPDATE_SETTINGS.md). Drawn into the Settings content area
 * at (x, y), width x height. Coordinates below are relative to that area.
 *
 * It only shows what the update backend says and sends the owner's presses
 * back; it never touches slots, signatures or the network itself.
 */

#define STARSTRUCK_UPDATES_PAGE_CARD_Y 44
#define STARSTRUCK_UPDATES_PAGE_CARD_HEIGHT 40U
#define STARSTRUCK_UPDATES_PAGE_VERSION_Y 92
#define STARSTRUCK_UPDATES_PAGE_SWITCH_Y 106
#define STARSTRUCK_UPDATES_PAGE_SWITCH_STEP 22
#define STARSTRUCK_UPDATES_PAGE_SWITCH_ROW_HEIGHT 20U
#define STARSTRUCK_UPDATES_PAGE_SWITCH_WIDTH 34U
#define STARSTRUCK_UPDATES_PAGE_SWITCH_HEIGHT 16U
#define STARSTRUCK_UPDATES_PAGE_ROLLBACK_Y 176
#define STARSTRUCK_UPDATES_PAGE_FOOTER_Y 214
#define STARSTRUCK_UPDATES_PAGE_BUTTON_HEIGHT 20U
#define STARSTRUCK_UPDATES_PAGE_MIN_WIDTH 300U
#define STARSTRUCK_UPDATES_PAGE_MIN_HEIGHT 210U

/* The three switches, top to bottom. */
enum starstruck_updates_page_switch {
    STARSTRUCK_UPDATES_PAGE_AUTO_CHECK = 0,
    STARSTRUCK_UPDATES_PAGE_INSTALL_AUTOMATIC,
    STARSTRUCK_UPDATES_PAGE_RECOVERY_POINT,
    STARSTRUCK_UPDATES_PAGE_SWITCHES
};

enum starstruck_updates_page_result {
    STARSTRUCK_UPDATES_PAGE_RESULT_NONE = 0,
    STARSTRUCK_UPDATES_PAGE_RESULT_DONE,
    STARSTRUCK_UPDATES_PAGE_RESULT_ERROR
};

struct starstruck_updates_page {
    struct starstruck_update_view view;
    uint8_t have_view;
    uint8_t result;
    /* An enum starstruck_update_error, when result is ERROR. */
    uint8_t error;
    /* Roll back was pressed once and waits for Confirm. */
    uint8_t rollback_armed;
};

void starstruck_updates_page_init(struct starstruck_updates_page *page);

/* Read the backend again (when the page is shown and after each press). */
void starstruck_updates_page_refresh(struct starstruck_updates_page *page,
                                     const struct starstruck_update_backend *backend);

void starstruck_updates_page_draw(struct starstruck_renderer2d *renderer,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height,
                                  const struct starstruck_updates_page *page);

/* A left click at (x, y) in the area. Returns 1 when the page must redraw. */
int starstruck_updates_page_click(struct starstruck_updates_page *page,
                                  const struct starstruck_update_backend *backend,
                                  uint32_t width, uint32_t height,
                                  int32_t x, int32_t y);

/*
 * The button in the status card and the command it sends, or 0 / COMMAND_COUNT
 * when the status has none (an update is running).
 */
uint32_t starstruck_updates_page_action(const struct starstruck_updates_page *page);
int starstruck_updates_page_action_rect(const struct starstruck_updates_page *page,
                                        uint32_t width, uint32_t height,
                                        int32_t *x, int32_t *y, uint32_t *button_width);
/* The clickable row of one switch, and the switch itself inside it. */
int starstruck_updates_page_switch_rect(uint32_t width, uint32_t height,
                                        uint32_t which, int32_t *x, int32_t *y,
                                        uint32_t *row_width);
int starstruck_updates_page_rollback_rect(const struct starstruck_updates_page *page,
                                          uint32_t width, uint32_t height,
                                          int32_t *x, int32_t *y,
                                          uint32_t *button_width);

/* "2026-12-15 01:50" (UTC) for seconds since 1970; returns the length. */
uint32_t starstruck_updates_page_format_time(uint64_t seconds, char *out,
                                             uint32_t capacity);

#endif
