#ifndef STARSTRUCK_X86_64_SECURITY_SOURCE_H
#define STARSTRUCK_X86_64_SECURITY_SOURCE_H

#include <stdint.h>

/*
 * How Settings > Security reads the machine's protection state and asks for
 * a recovery action (docs/architecture/builtin-apps.md 2.4 and 3.2, item 3).
 * The page only ever talks to a `struct starstruck_security_backend`. The
 * facts belong to Security and recovery: the boot loader's Secure Boot and
 * manifest check (docs/security/SECURITY_DESIGN.md section 4), Sentinel's
 * recovery image and recovery points (section 6), and the crash and boot
 * records in boot/state/. Their service fills this plain C view. Until it
 * exists, `starstruck_security_placeholder_init` reports every fact as
 * unknown, never pretends anything is on, and the page says "SAMPLE DATA".
 *
 * The boot-info SECURE_BOOT flag is not used here: the loader never sets it
 * yet, so reading it would wrongly say "off" on every machine.
 *
 * Fixed size and copied out: no heap, no pointers into the service.
 */

/* UEFI Secure Boot as the loader saw it. */
enum starstruck_security_secure_boot {
    STARSTRUCK_SECURITY_SECURE_BOOT_UNKNOWN = 0,
    STARSTRUCK_SECURITY_SECURE_BOOT_ON,
    STARSTRUCK_SECURITY_SECURE_BOOT_OFF,
    STARSTRUCK_SECURITY_SECURE_BOOT_COUNT
};

/* Whether this start's system files matched the signed boot manifest. */
enum starstruck_security_boot_check {
    STARSTRUCK_SECURITY_BOOT_CHECK_UNKNOWN = 0,
    STARSTRUCK_SECURITY_BOOT_CHECK_VERIFIED,
    STARSTRUCK_SECURITY_BOOT_CHECK_UNVERIFIED,
    STARSTRUCK_SECURITY_BOOT_CHECK_COUNT
};

/* Sentinel's recovery image. */
enum starstruck_security_recovery {
    STARSTRUCK_SECURITY_RECOVERY_UNKNOWN = 0,
    STARSTRUCK_SECURITY_RECOVERY_READY,
    STARSTRUCK_SECURITY_RECOVERY_MISSING,
    STARSTRUCK_SECURITY_RECOVERY_DAMAGED,
    STARSTRUCK_SECURITY_RECOVERY_COUNT
};

/* The newest problem in the crash and boot-state records. */
enum starstruck_security_problem {
    STARSTRUCK_SECURITY_PROBLEM_UNKNOWN = 0,
    STARSTRUCK_SECURITY_PROBLEM_NONE,
    STARSTRUCK_SECURITY_PROBLEM_CRASH,
    STARSTRUCK_SECURITY_PROBLEM_START_FAILED,
    STARSTRUCK_SECURITY_PROBLEM_UPDATE_UNDONE,
    STARSTRUCK_SECURITY_PROBLEM_COUNT
};

/* A virus and threat check; there is none yet, so the page says so. */
enum starstruck_security_threat_check {
    STARSTRUCK_SECURITY_THREAT_NOT_BUILT = 0,
    STARSTRUCK_SECURITY_THREAT_ON,
    STARSTRUCK_SECURITY_THREAT_OFF,
    STARSTRUCK_SECURITY_THREAT_COUNT
};

enum starstruck_security_command {
    STARSTRUCK_SECURITY_MAKE_RECOVERY_POINT = 0,
    /* Restart into Sentinel; the page asks once before sending it. */
    STARSTRUCK_SECURITY_RESTART_TO_RECOVERY,
    STARSTRUCK_SECURITY_COMMAND_COUNT
};

enum starstruck_security_error {
    STARSTRUCK_SECURITY_OK = 0,
    STARSTRUCK_SECURITY_ERROR_BUSY,
    STARSTRUCK_SECURITY_ERROR_NO_SPACE,
    STARSTRUCK_SECURITY_ERROR_RECOVERY_NOT_READY,
    /* No security service behind the page yet. */
    STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED,
    STARSTRUCK_SECURITY_ERROR_COUNT
};

struct starstruck_security_view {
    /* Goes up whenever anything below changes. */
    uint32_t generation;
    /* 1 while this is the placeholder. */
    uint8_t sample_data;
    uint8_t secure_boot;
    uint8_t boot_check;
    uint8_t recovery;
    uint8_t last_problem;
    uint8_t threat_check;
    uint8_t reserved[2];
    /* How many recovery points Sentinel keeps. */
    uint32_t recovery_points;
    /* Seconds since 1970; 0 = not known. */
    uint64_t last_problem_time;
    uint64_t last_recovery_point_time;
};

struct starstruck_security_backend {
    void *context;
    int (*view)(void *context, struct starstruck_security_view *out);
    /* Returns an enum starstruck_security_error. */
    uint32_t (*command)(void *context, uint32_t command);
};

/* Safe wrappers: a missing backend or call reads as nothing / NOT_CONNECTED,
 * and an out-of-range value from the other side is never shown. */
int starstruck_security_view(const struct starstruck_security_backend *backend,
                             struct starstruck_security_view *out);
uint32_t starstruck_security_command(const struct starstruck_security_backend *backend,
                                     uint32_t command);

/*
 * PLACEHOLDER until Security and recovery connect their service: every fact
 * unknown, no recovery points, and every action answered NOT_CONNECTED.
 * It never touches the firmware, a slot, storage or the network.
 */
struct starstruck_security_placeholder {
    struct starstruck_security_view state;
};

void starstruck_security_placeholder_init(
    struct starstruck_security_placeholder *placeholder,
    struct starstruck_security_backend *backend);

#endif
