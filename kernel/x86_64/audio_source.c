#include "audio_source.h"

int starstruck_audio_snapshot(const struct starstruck_audio_backend *backend,
                              struct starstruck_audio_snapshot *out)
{
    if (backend == 0 || backend->snapshot == 0 || out == 0)
        return 0;
    return backend->snapshot(backend->context, out);
}

int starstruck_audio_set_volume(const struct starstruck_audio_backend *backend,
                                uint32_t direction, uint32_t percent)
{
    if (backend == 0 || backend->set_volume == 0 ||
        direction >= STARSTRUCK_AUDIO_DIRECTIONS || percent > 100U)
        return 0;
    return backend->set_volume(backend->context, direction, percent);
}

int starstruck_audio_set_mute(const struct starstruck_audio_backend *backend,
                              uint32_t direction, uint32_t muted)
{
    if (backend == 0 || backend->set_mute == 0 ||
        direction >= STARSTRUCK_AUDIO_DIRECTIONS)
        return 0;
    return backend->set_mute(backend->context, direction, muted != 0U);
}

int starstruck_audio_set_default(const struct starstruck_audio_backend *backend,
                                 uint32_t direction, uint32_t device_id)
{
    if (backend == 0 || backend->set_default == 0 ||
        direction >= STARSTRUCK_AUDIO_DIRECTIONS)
        return 0;
    return backend->set_default(backend->context, direction, device_id);
}

int starstruck_audio_set_surround(const struct starstruck_audio_backend *backend,
                                  uint32_t on)
{
    if (backend == 0 || backend->set_surround == 0)
        return 0;
    return backend->set_surround(backend->context, on != 0U);
}

int starstruck_audio_driver_info(const struct starstruck_audio_backend *backend,
                                 uint32_t device_id,
                                 struct starstruck_audio_driver_info *out)
{
    if (backend == 0 || backend->driver_info == 0 || out == 0)
        return 0;
    return backend->driver_info(backend->context, device_id, out);
}

int starstruck_audio_set_enabled(const struct starstruck_audio_backend *backend,
                                 uint32_t device_id, uint32_t enabled)
{
    if (backend == 0 || backend->set_enabled == 0)
        return 0;
    return backend->set_enabled(backend->context, device_id, enabled != 0U);
}

int starstruck_audio_restart_driver(const struct starstruck_audio_backend *backend,
                                    uint32_t device_id)
{
    if (backend == 0 || backend->restart_driver == 0)
        return 0;
    return backend->restart_driver(backend->context, device_id);
}

void starstruck_audio_copy_snapshot(struct starstruck_audio_snapshot *out,
                                    const struct starstruck_audio_snapshot *in)
{
    /* Byte by byte through volatile so the compiler never calls memcpy,
     * which the freestanding kernel does not have. */
    volatile uint8_t *to = (volatile uint8_t *)out;
    const volatile uint8_t *from = (const volatile uint8_t *)in;
    uint32_t i;
    if (out == 0 || in == 0)
        return;
    for (i = 0U; i < sizeof(*out); ++i)
        to[i] = from[i];
}

const struct starstruck_audio_device *starstruck_audio_default_device(
    const struct starstruck_audio_snapshot *snapshot, uint32_t direction)
{
    uint32_t i;
    if (snapshot == 0 || direction >= STARSTRUCK_AUDIO_DIRECTIONS)
        return 0;
    for (i = 0U; i < snapshot->count[direction] &&
                 i < STARSTRUCK_AUDIO_MAX_DEVICES; ++i)
        if (snapshot->devices[direction][i].is_default != 0U)
            return &snapshot->devices[direction][i];
    return 0;
}

/* ---- PLACEHOLDER: sample devices until Drivers provide the real ones ---- */

static void copy_name(char *out, const char *name)
{
    uint32_t i = 0U;
    while (name[i] != '\0' && i + 1U < STARSTRUCK_AUDIO_NAME_MAX) {
        out[i] = name[i];
        ++i;
    }
    while (i < STARSTRUCK_AUDIO_NAME_MAX)
        out[i++] = '\0';
}

static void add_device(struct starstruck_audio_snapshot *state, uint32_t direction,
                       uint32_t id, uint8_t kind, uint8_t channels, const char *name)
{
    struct starstruck_audio_device *device;
    uint32_t index = state->count[direction];
    if (index >= STARSTRUCK_AUDIO_MAX_DEVICES)
        return;
    device = &state->devices[direction][index];
    device->id = id;
    device->kind = kind;
    device->channels = channels;
    device->is_default = index == 0U ? 1U : 0U;
    device->enabled = 1U;
    copy_name(device->name, name);
    state->count[direction] = (uint8_t)(index + 1U);
}

static struct starstruck_audio_device *find(struct starstruck_audio_snapshot *state,
                                            uint32_t device_id, uint32_t *direction)
{
    uint32_t d, i;
    for (d = 0U; d < STARSTRUCK_AUDIO_DIRECTIONS; ++d)
        for (i = 0U; i < state->count[d]; ++i)
            if (state->devices[d][i].id == device_id) {
                if (direction != 0)
                    *direction = d;
                return &state->devices[d][i];
            }
    return 0;
}

/* Virtual surround mixes down to two ears, so it only suits headphones. */
static void update_surround_support(struct starstruck_audio_snapshot *state)
{
    const struct starstruck_audio_device *out =
        starstruck_audio_default_device(state, STARSTRUCK_AUDIO_OUTPUT);
    state->surround_supported = out != 0 &&
        (out->kind == STARSTRUCK_AUDIO_KIND_HEADPHONES ||
         out->kind == STARSTRUCK_AUDIO_KIND_USB) ? 1U : 0U;
}

static int sample_snapshot(void *context, struct starstruck_audio_snapshot *out)
{
    starstruck_audio_copy_snapshot(out,
        &((struct starstruck_audio_placeholder *)context)->state);
    return 1;
}

static int sample_set_volume(void *context, uint32_t direction, uint32_t percent)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    if (state->volume[direction] != (uint8_t)percent) {
        state->volume[direction] = (uint8_t)percent;
        ++state->generation;
    }
    return 1;
}

static int sample_set_mute(void *context, uint32_t direction, uint32_t muted)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    if (state->muted[direction] != (uint8_t)muted) {
        state->muted[direction] = (uint8_t)muted;
        ++state->generation;
    }
    return 1;
}

static int sample_set_default(void *context, uint32_t direction, uint32_t device_id)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    uint32_t found_direction = 0U, i;
    struct starstruck_audio_device *device = find(state, device_id, &found_direction);
    if (device == 0 || found_direction != direction || device->enabled == 0U)
        return 0;
    if (device->is_default != 0U)
        return 1;
    for (i = 0U; i < state->count[direction]; ++i)
        state->devices[direction][i].is_default = 0U;
    device->is_default = 1U;
    update_surround_support(state);
    if (state->surround_supported == 0U)
        state->surround_on = 0U;
    ++state->generation;
    return 1;
}

static int sample_set_surround(void *context, uint32_t on)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    if (on != 0U && state->surround_supported == 0U)
        return 0;
    if (state->surround_on != (uint8_t)on) {
        state->surround_on = (uint8_t)on;
        ++state->generation;
    }
    return 1;
}

static int sample_driver_info(void *context, uint32_t device_id,
                              struct starstruck_audio_driver_info *out)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    struct starstruck_audio_device *device = find(state, device_id, 0);
    static const char *const buses[] = { "PCI", "PCI", "HDMI", "USB", "PCI", "PCI" };
    uint32_t i;
    if (device == 0)
        return 0;
    for (i = 0U; i < sizeof(*out); ++i)
        ((volatile uint8_t *)out)[i] = 0U;
    copy_name(out->driver, "SAMPLE DRIVER");
    copy_name(out->version, "0.0");
    copy_name(out->bus, device->kind < 6U ? buses[device->kind] : "PCI");
    out->sample_rate = 48000U;
    out->bits = 24U;
    out->status = device->enabled != 0U ? STARSTRUCK_AUDIO_DRIVER_WORKING :
        STARSTRUCK_AUDIO_DRIVER_NOT_STARTED;
    return 1;
}

static int sample_set_enabled(void *context, uint32_t device_id, uint32_t enabled)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    struct starstruck_audio_device *device = find(state, device_id, 0);
    /* Pick another default first, so sound always has somewhere to go. */
    if (device == 0 || (enabled == 0U && device->is_default != 0U))
        return 0;
    if (device->enabled != (uint8_t)enabled) {
        device->enabled = (uint8_t)enabled;
        ++state->generation;
    }
    return 1;
}

static int sample_restart_driver(void *context, uint32_t device_id)
{
    struct starstruck_audio_snapshot *state =
        &((struct starstruck_audio_placeholder *)context)->state;
    return find(state, device_id, 0) != 0;
}

void starstruck_audio_placeholder_init(
    struct starstruck_audio_placeholder *placeholder,
    struct starstruck_audio_backend *backend)
{
    struct starstruck_audio_snapshot *state;
    uint32_t i;
    if (placeholder == 0 || backend == 0)
        return;
    state = &placeholder->state;
    for (i = 0U; i < sizeof(*state); ++i)
        ((volatile uint8_t *)state)[i] = 0U;
    state->generation = 1U;
    state->sample_data = 1U;
    add_device(state, STARSTRUCK_AUDIO_OUTPUT, 1U,
               STARSTRUCK_AUDIO_KIND_SPEAKERS, 2U, "SPEAKERS");
    add_device(state, STARSTRUCK_AUDIO_OUTPUT, 2U,
               STARSTRUCK_AUDIO_KIND_HEADPHONES, 2U, "HEADPHONES");
    add_device(state, STARSTRUCK_AUDIO_OUTPUT, 3U,
               STARSTRUCK_AUDIO_KIND_DISPLAY, 2U, "MONITOR OVER HDMI");
    add_device(state, STARSTRUCK_AUDIO_INPUT, 11U,
               STARSTRUCK_AUDIO_KIND_MICROPHONE, 1U, "BUILT-IN MICROPHONE");
    add_device(state, STARSTRUCK_AUDIO_INPUT, 12U,
               STARSTRUCK_AUDIO_KIND_USB, 1U, "USB HEADSET MIC");
    state->volume[STARSTRUCK_AUDIO_OUTPUT] = 60U;
    state->volume[STARSTRUCK_AUDIO_INPUT] = 80U;
    update_surround_support(state);

    backend->context = placeholder;
    backend->snapshot = sample_snapshot;
    backend->set_volume = sample_set_volume;
    backend->set_mute = sample_set_mute;
    backend->set_default = sample_set_default;
    backend->set_surround = sample_set_surround;
    backend->driver_info = sample_driver_info;
    backend->set_enabled = sample_set_enabled;
    backend->restart_driver = sample_restart_driver;
}
