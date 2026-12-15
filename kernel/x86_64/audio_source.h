#ifndef STARSTRUCK_X86_64_AUDIO_SOURCE_H
#define STARSTRUCK_X86_64_AUDIO_SOURCE_H

#include <stdint.h>

/*
 * How the desktop reads and changes sound (docs/architecture/builtin-apps.md
 * 2.6 and 3.3). The audio menu and Settings > Sound only ever talk to a
 * `struct starstruck_audio_backend`. The Drivers work will provide the real
 * one; until then `starstruck_audio_placeholder_init` gives sample devices
 * that make no sound, and the screens say so (`sample_data`).
 *
 * Everything is fixed size and copied out: no heap, no pointers into driver
 * memory. Every change call returns 1 when done and 0 when refused.
 */

#define STARSTRUCK_AUDIO_MAX_DEVICES 4U
#define STARSTRUCK_AUDIO_NAME_MAX 32U

enum starstruck_audio_direction {
    STARSTRUCK_AUDIO_OUTPUT = 0,
    STARSTRUCK_AUDIO_INPUT = 1,
    STARSTRUCK_AUDIO_DIRECTIONS = 2
};

enum starstruck_audio_kind {
    STARSTRUCK_AUDIO_KIND_SPEAKERS = 0,
    STARSTRUCK_AUDIO_KIND_HEADPHONES,
    /* A monitor or TV over HDMI or DisplayPort. */
    STARSTRUCK_AUDIO_KIND_DISPLAY,
    STARSTRUCK_AUDIO_KIND_USB,
    STARSTRUCK_AUDIO_KIND_MICROPHONE,
    STARSTRUCK_AUDIO_KIND_LINE_IN
};

enum starstruck_audio_driver_status {
    STARSTRUCK_AUDIO_DRIVER_WORKING = 0,
    STARSTRUCK_AUDIO_DRIVER_NOT_STARTED,
    STARSTRUCK_AUDIO_DRIVER_FAILED
};

struct starstruck_audio_device {
    /* Stable while the device stays plugged in. */
    uint32_t id;
    uint8_t kind;
    uint8_t channels;
    uint8_t is_default;
    uint8_t enabled;
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_AUDIO_NAME_MAX];
};

struct starstruck_audio_snapshot {
    /* Goes up whenever anything below changes, so screens redraw only then. */
    uint32_t generation;
    /* 1 while these are sample devices from the placeholder, not hardware. */
    uint8_t sample_data;
    /* Whether virtual surround works on the default output, and is on. */
    uint8_t surround_supported;
    uint8_t surround_on;
    uint8_t reserved;
    uint8_t count[STARSTRUCK_AUDIO_DIRECTIONS];
    /* 0 to 100. */
    uint8_t volume[STARSTRUCK_AUDIO_DIRECTIONS];
    uint8_t muted[STARSTRUCK_AUDIO_DIRECTIONS];
    struct starstruck_audio_device
        devices[STARSTRUCK_AUDIO_DIRECTIONS][STARSTRUCK_AUDIO_MAX_DEVICES];
};

struct starstruck_audio_driver_info {
    char driver[STARSTRUCK_AUDIO_NAME_MAX];
    char version[16];
    /* "PCI", "USB", "HDMI", "VIRTIO" and so on. */
    char bus[16];
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t sample_rate;
    uint8_t bits;
    uint8_t status;
    uint8_t reserved[2];
    /* Why it failed, when status is FAILED. */
    char reason[STARSTRUCK_AUDIO_NAME_MAX];
};

struct starstruck_audio_backend {
    void *context;
    int (*snapshot)(void *context, struct starstruck_audio_snapshot *out);
    int (*set_volume)(void *context, uint32_t direction, uint32_t percent);
    int (*set_mute)(void *context, uint32_t direction, uint32_t muted);
    int (*set_default)(void *context, uint32_t direction, uint32_t device_id);
    int (*set_surround)(void *context, uint32_t on);
    int (*driver_info)(void *context, uint32_t device_id,
                       struct starstruck_audio_driver_info *out);
    /* These two change the system; the real ones go through the broker. */
    int (*set_enabled)(void *context, uint32_t device_id, uint32_t enabled);
    int (*restart_driver)(void *context, uint32_t device_id);
};

/* Safe wrappers: each returns 0 when the backend or the call is missing. */
int starstruck_audio_snapshot(const struct starstruck_audio_backend *backend,
                              struct starstruck_audio_snapshot *out);
int starstruck_audio_set_volume(const struct starstruck_audio_backend *backend,
                                uint32_t direction, uint32_t percent);
int starstruck_audio_set_mute(const struct starstruck_audio_backend *backend,
                              uint32_t direction, uint32_t muted);
int starstruck_audio_set_default(const struct starstruck_audio_backend *backend,
                                 uint32_t direction, uint32_t device_id);
int starstruck_audio_set_surround(const struct starstruck_audio_backend *backend,
                                  uint32_t on);
int starstruck_audio_driver_info(const struct starstruck_audio_backend *backend,
                                 uint32_t device_id,
                                 struct starstruck_audio_driver_info *out);
int starstruck_audio_set_enabled(const struct starstruck_audio_backend *backend,
                                 uint32_t device_id, uint32_t enabled);
int starstruck_audio_restart_driver(const struct starstruck_audio_backend *backend,
                                    uint32_t device_id);

/* Copy a snapshot without memcpy (the kernel is freestanding). */
void starstruck_audio_copy_snapshot(struct starstruck_audio_snapshot *out,
                                    const struct starstruck_audio_snapshot *in);

/* The default device of one direction, or 0 when there is none. */
const struct starstruck_audio_device *starstruck_audio_default_device(
    const struct starstruck_audio_snapshot *snapshot, uint32_t direction);

/*
 * PLACEHOLDER until Drivers provide the real interface: three sample outputs
 * and two sample inputs that remember what you pick but make no sound.
 */
struct starstruck_audio_placeholder {
    struct starstruck_audio_snapshot state;
};

void starstruck_audio_placeholder_init(
    struct starstruck_audio_placeholder *placeholder,
    struct starstruck_audio_backend *backend);

#endif
