#ifndef STARSTRUCK_X86_64_USER_DATA_STORE_H
#define STARSTRUCK_X86_64_USER_DATA_STORE_H

#include <stddef.h>
#include <stdint.h>
#include "user_data.h"

/*
 * Save and load calls for two small things kept on the user data disk next
 * to Files and Settings (docs/architecture/storage.md, "Setup state and
 * account name"):
 *
 *  - Security and recovery's 32-byte setup-state record, slots A and B
 *    (rust/kernel/src/setup_state.rs). This code keeps the bytes exactly;
 *    choosing a slot and checking a record stay with setup_state.rs.
 *  - The account name: the user name and the display name. Never a
 *    password.
 *
 * Each save writes the whole user data file again in one crash-safe step
 * (a power cut leaves the previous save or the new one, never a mix) and
 * returns once the data is written, flushed and read back. Call these from
 * the desktop task (where setup and the apps run), after the desktop has
 * started; before that, loads find nothing and saves keep the value only
 * in memory. Nothing here logs a name or a record.
 */

enum starstruck_user_data_store_result {
    /* Save: on the disk. Load: found and copied out. */
    STARSTRUCK_USER_DATA_STORE_OK = 0,
    /* Load: nothing saved (or no disk, or not loaded yet). */
    STARSTRUCK_USER_DATA_STORE_NOTHING_SAVED = 1,
    /*
     * Save: kept in memory until restart only: there is no user data disk,
     * saving is off (an earlier save failed or the disk could not be
     * repaired), or this write failed (saving is then off). Loads in this
     * boot still return the value.
     */
    STARSTRUCK_USER_DATA_STORE_UNTIL_RESTART = 2,
    /* A bad argument; nothing changed. */
    STARSTRUCK_USER_DATA_STORE_INVALID = 3
};

#define STARSTRUCK_USER_DATA_SETUP_SLOT_A 0U
#define STARSTRUCK_USER_DATA_SETUP_SLOT_B 1U

/* Save the 32-byte `record` into `slot` (A or B). The other slot is kept. */
uint32_t starstruck_user_data_setup_save(uint32_t slot, const uint8_t *record);

/* Copy the 32-byte record saved in `slot` into `record`. */
uint32_t starstruck_user_data_setup_load(uint32_t slot, uint8_t *record);

/*
 * Save the account name: `user_name` (1 to 32 bytes) and `display_name`
 * (0 to 255 bytes, UTF-8), both ending in a zero byte, with no control
 * characters. Replaces any name saved before.
 */
uint32_t starstruck_user_data_account_save(const char *user_name, const char *display_name);

/*
 * Copy the saved names, each ending in a zero byte. `user_capacity` must
 * be at least 33 and `display_capacity` at least 256.
 */
uint32_t starstruck_user_data_account_load(
    char *user_name, size_t user_capacity, char *display_name, size_t display_capacity);

#endif
