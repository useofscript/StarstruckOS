#ifndef STARSTRUCK_X86_64_UPDATE_SOURCE_H
#define STARSTRUCK_X86_64_UPDATE_SOURCE_H

#include <stdint.h>

/*
 * How Settings > Updates reads and changes updates
 * (docs/architecture/builtin-apps.md 2.4 and 3.2). The page only ever talks
 * to a `struct starstruck_update_backend`. The rules live with Security and
 * recovery in rust/kernel/src/update_settings.rs (docs/security/
 * UPDATE_SETTINGS.md); the real backend hands their `page_status`,
 * `rollback_status` and settings over in this plain C form and passes the
 * page's commands to their `apply`. Until it exists,
 * `starstruck_update_placeholder_init` gives a sample machine that never
 * checks or installs anything, and the page says so (`sample_data`).
 *
 * Fixed size and copied out: no heap, no pointers into the service.
 */

/* The top line of the page; mirrors update_settings::PageStatus. */
enum starstruck_update_status {
    STARSTRUCK_UPDATE_STATUS_WORKING = 0,
    STARSTRUCK_UPDATE_STATUS_RESTART_NEEDED,
    STARSTRUCK_UPDATE_STATUS_UPDATE_READY,
    STARSTRUCK_UPDATE_STATUS_CLOCK_UNKNOWN,
    STARSTRUCK_UPDATE_STATUS_PAUSED,
    STARSTRUCK_UPDATE_STATUS_UP_TO_DATE,
    STARSTRUCK_UPDATE_STATUS_CHECKS_OFF,
    STARSTRUCK_UPDATE_STATUS_COUNT
};

/* Whether roll back can be offered; mirrors update_settings::RollbackStatus. */
enum starstruck_update_rollback {
    STARSTRUCK_UPDATE_ROLLBACK_AVAILABLE = 0,
    STARSTRUCK_UPDATE_ROLLBACK_NO_PREVIOUS,
    STARSTRUCK_UPDATE_ROLLBACK_PREVIOUS_DAMAGED,
    STARSTRUCK_UPDATE_ROLLBACK_PREVIOUS_HAS_HOLES,
    STARSTRUCK_UPDATE_ROLLBACK_IN_PROGRESS,
    STARSTRUCK_UPDATE_ROLLBACK_COUNT
};

/* What the owner pressed; mirrors update_settings::Command. */
enum starstruck_update_command {
    STARSTRUCK_UPDATE_CHECK_NOW = 0,
    /* arg 1 = on, 0 = off. */
    STARSTRUCK_UPDATE_SET_AUTO_CHECK,
    /* arg 1 = install by itself ("Automatically"), 0 = "Ask me". */
    STARSTRUCK_UPDATE_SET_INSTALL_AUTOMATIC,
    STARSTRUCK_UPDATE_SET_RECOVERY_POINT,
    STARSTRUCK_UPDATE_RESUME,
    STARSTRUCK_UPDATE_INSTALL_NOW,
    STARSTRUCK_UPDATE_ROLL_BACK,
    /* An ordinary restart request; the update logic never asks for one. */
    STARSTRUCK_UPDATE_RESTART_NOW,
    STARSTRUCK_UPDATE_COMMAND_COUNT
};

/* Why a command was not carried out; mirrors update_settings::CommandError. */
enum starstruck_update_error {
    STARSTRUCK_UPDATE_OK = 0,
    STARSTRUCK_UPDATE_ERROR_BUSY,
    STARSTRUCK_UPDATE_ERROR_NO_NETWORK,
    STARSTRUCK_UPDATE_ERROR_CLOCK_UNKNOWN,
    STARSTRUCK_UPDATE_ERROR_NOTHING_TO_INSTALL,
    STARSTRUCK_UPDATE_ERROR_RESTART_PENDING,
    STARSTRUCK_UPDATE_ERROR_CANNOT_ROLL_BACK,
    /* No update service behind the page yet. */
    STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED,
    STARSTRUCK_UPDATE_ERROR_COUNT
};

struct starstruck_update_view {
    /* Goes up whenever anything below changes. */
    uint32_t generation;
    /* 1 while this is the placeholder's sample machine. */
    uint8_t sample_data;
    uint8_t status;
    uint8_t rollback;
    /* The owner's settings (defaults: off, ask me, on). */
    uint8_t auto_check;
    uint8_t install_automatic;
    uint8_t recovery_point;
    uint8_t reserved[2];
    /* Release in RESTART_NEEDED / UPDATE_READY. */
    uint64_t status_release;
    /* Seconds since 1970: last good check for UP_TO_DATE and CHECKS_OFF,
     * end of the pause for PAUSED. 0 = never / not yet. */
    uint64_t status_time;
    /* Release roll back would go to, for AVAILABLE. */
    uint64_t rollback_release;
    /* The running release; 0 = a development build with no release id. */
    uint64_t current_release;
};

struct starstruck_update_backend {
    void *context;
    int (*view)(void *context, struct starstruck_update_view *out);
    /* Returns an enum starstruck_update_error. */
    uint32_t (*command)(void *context, uint32_t command, uint32_t arg);
};

/* Safe wrappers: a missing backend or call reads as nothing / NOT_CONNECTED. */
int starstruck_update_view(const struct starstruck_update_backend *backend,
                           struct starstruck_update_view *out);
uint32_t starstruck_update_command(const struct starstruck_update_backend *backend,
                                   uint32_t command, uint32_t arg);

/*
 * PLACEHOLDER until Security and recovery connect the update service: a
 * development build with one slot that remembers its switches until restart
 * and answers every action with NOT_CONNECTED. It never touches a network,
 * a slot or storage.
 */
struct starstruck_update_placeholder {
    struct starstruck_update_view state;
};

void starstruck_update_placeholder_init(
    struct starstruck_update_placeholder *placeholder,
    struct starstruck_update_backend *backend);

#endif
