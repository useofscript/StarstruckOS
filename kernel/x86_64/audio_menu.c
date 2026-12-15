#include "audio_menu.h"

/* Colours shared with the start menu and Settings. */
#define AUDIO_INK 0x1B3A52U
#define AUDIO_MUTED 0x6A8399U
#define AUDIO_ACCENT 0x2F7FC8U
#define AUDIO_PANE 0xF2F8FCU
#define AUDIO_TRACK 0xC9DCEAU
#define AUDIO_SWITCH_ON 0x3A8EDBU
#define AUDIO_SWITCH_OFF 0xA9BBCAU
#define AUDIO_RED 0xD9534FU
#define AUDIO_AMBER 0xB7791FU

static int inside(int32_t x, int32_t y, int32_t left, int32_t top,
                  uint32_t width, uint32_t height)
{
    return x >= left && y >= top &&
        (int64_t)x < (int64_t)left + width && (int64_t)y < (int64_t)top + height;
}

void starstruck_audio_menu_init(struct starstruck_audio_menu *menu)
{
    volatile uint8_t *bytes = (volatile uint8_t *)menu;
    uint32_t i;
    if (menu == 0)
        return;
    for (i = 0U; i < sizeof(*menu); ++i)
        bytes[i] = 0U;
}

int starstruck_audio_menu_refresh(struct starstruck_audio_menu *menu,
                                  const struct starstruck_audio_backend *backend)
{
    struct starstruck_audio_snapshot fresh;
    uint32_t old;
    if (menu == 0 || !starstruck_audio_snapshot(backend, &fresh))
        return 0;
    old = menu->snapshot.generation;
    starstruck_audio_copy_snapshot(&menu->snapshot, &fresh);
    return fresh.generation != old;
}

void starstruck_audio_menu_open(struct starstruck_audio_menu *menu,
                                const struct starstruck_audio_backend *backend)
{
    if (menu == 0)
        return;
    menu->list = STARSTRUCK_AUDIO_MENU_LIST_NONE;
    menu->dragging = 0U;
    menu->refused = 0U;
    (void)starstruck_audio_menu_refresh(menu, backend);
}

/* After a change: remember whether it was refused and read the new state. */
static int changed(struct starstruck_audio_menu *menu,
                   const struct starstruck_audio_backend *backend, int done)
{
    menu->refused = done ? 0U : 1U;
    (void)starstruck_audio_menu_refresh(menu, backend);
    return STARSTRUCK_AUDIO_MENU_REDRAW;
}

static uint32_t slider_percent(int32_t x)
{
    int32_t dx = x - STARSTRUCK_AUDIO_MENU_SLIDER_X;
    if (dx <= 0)
        return 0U;
    if ((uint32_t)dx >= STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH)
        return 100U;
    return ((uint32_t)dx * 100U + STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH / 2U) /
        STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH;
}

static int set_volume_at(struct starstruck_audio_menu *menu,
                         const struct starstruck_audio_backend *backend, int32_t x)
{
    uint32_t percent = slider_percent(x);
    int done;
    if (percent == menu->snapshot.volume[STARSTRUCK_AUDIO_OUTPUT] &&
        menu->snapshot.muted[STARSTRUCK_AUDIO_OUTPUT] == 0U)
        return STARSTRUCK_AUDIO_MENU_NOTHING;
    done = starstruck_audio_set_volume(backend, STARSTRUCK_AUDIO_OUTPUT, percent);
    /* Moving the slider unmutes, as on Windows. */
    if (done && menu->snapshot.muted[STARSTRUCK_AUDIO_OUTPUT] != 0U && percent != 0U)
        done = starstruck_audio_set_mute(backend, STARSTRUCK_AUDIO_OUTPUT, 0U);
    return changed(menu, backend, done);
}

/* Where the dropped-down list of `direction` starts, relative to the menu. */
static void list_origin(uint32_t direction, int32_t *x, int32_t *y, uint32_t *width)
{
    if (direction == STARSTRUCK_AUDIO_OUTPUT) {
        *x = STARSTRUCK_AUDIO_MENU_OUTPUT_X;
        *y = STARSTRUCK_AUDIO_MENU_OUTPUT_Y;
        *width = STARSTRUCK_AUDIO_MENU_OUTPUT_WIDTH;
    } else {
        *x = STARSTRUCK_AUDIO_MENU_INPUT_X;
        *y = STARSTRUCK_AUDIO_MENU_INPUT_Y;
        *width = STARSTRUCK_AUDIO_MENU_INPUT_WIDTH;
    }
    *y += (int32_t)STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT + 2;
}

static int press_list(struct starstruck_audio_menu *menu,
                      const struct starstruck_audio_backend *backend,
                      int32_t x, int32_t y)
{
    uint32_t direction = (uint32_t)menu->list - 1U;
    uint32_t count = menu->snapshot.count[direction], row, width;
    int32_t left, top;
    const struct starstruck_audio_device *device;
    list_origin(direction, &left, &top, &width);
    /* Any press closes the list; a press on a row also picks that device. */
    menu->list = STARSTRUCK_AUDIO_MENU_LIST_NONE;
    if (count > STARSTRUCK_AUDIO_MAX_DEVICES)
        count = STARSTRUCK_AUDIO_MAX_DEVICES;
    if (!inside(x, y, left, top, width,
                count * (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP))
        return STARSTRUCK_AUDIO_MENU_REDRAW;
    row = (uint32_t)(y - top) / (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP;
    device = &menu->snapshot.devices[direction][row];
    if (device->enabled == 0U || device->is_default != 0U)
        return STARSTRUCK_AUDIO_MENU_REDRAW;
    return changed(menu, backend,
        starstruck_audio_set_default(backend, direction, device->id));
}

int starstruck_audio_menu_press(struct starstruck_audio_menu *menu,
                                const struct starstruck_audio_backend *backend,
                                int32_t x, int32_t y)
{
    const struct starstruck_audio_snapshot *s;
    if (menu == 0 || !inside(x, y, 0, 0, STARSTRUCK_AUDIO_MENU_WIDTH,
                             STARSTRUCK_AUDIO_MENU_HEIGHT))
        return STARSTRUCK_AUDIO_MENU_NOTHING;
    s = &menu->snapshot;
    if (menu->list != STARSTRUCK_AUDIO_MENU_LIST_NONE &&
        menu->list <= STARSTRUCK_AUDIO_DIRECTIONS)
        return press_list(menu, backend, x, y);
    menu->list = STARSTRUCK_AUDIO_MENU_LIST_NONE;

    if (inside(x, y, STARSTRUCK_AUDIO_MENU_MUTE_X, STARSTRUCK_AUDIO_MENU_MUTE_Y,
               STARSTRUCK_AUDIO_MENU_BUTTON, STARSTRUCK_AUDIO_MENU_BUTTON))
        return changed(menu, backend, starstruck_audio_set_mute(backend,
            STARSTRUCK_AUDIO_OUTPUT, s->muted[STARSTRUCK_AUDIO_OUTPUT] == 0U));
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_SLIDER_X - 6, STARSTRUCK_AUDIO_MENU_SLIDER_Y,
               STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH + 12U,
               STARSTRUCK_AUDIO_MENU_SLIDER_HEIGHT)) {
        menu->dragging = 1U;
        return set_volume_at(menu, backend, x) | STARSTRUCK_AUDIO_MENU_REDRAW;
    }
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_OUTPUT_X, STARSTRUCK_AUDIO_MENU_OUTPUT_Y,
               STARSTRUCK_AUDIO_MENU_OUTPUT_WIDTH, STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT)) {
        if (s->count[STARSTRUCK_AUDIO_OUTPUT] == 0U)
            return STARSTRUCK_AUDIO_MENU_NOTHING;
        menu->list = 1U + STARSTRUCK_AUDIO_OUTPUT;
        return STARSTRUCK_AUDIO_MENU_REDRAW;
    }
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_MIC_X, STARSTRUCK_AUDIO_MENU_INPUT_Y,
               STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT, STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT))
        return changed(menu, backend, starstruck_audio_set_mute(backend,
            STARSTRUCK_AUDIO_INPUT, s->muted[STARSTRUCK_AUDIO_INPUT] == 0U));
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_INPUT_X, STARSTRUCK_AUDIO_MENU_INPUT_Y,
               STARSTRUCK_AUDIO_MENU_INPUT_WIDTH, STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT)) {
        if (s->count[STARSTRUCK_AUDIO_INPUT] == 0U)
            return STARSTRUCK_AUDIO_MENU_NOTHING;
        menu->list = 1U + STARSTRUCK_AUDIO_INPUT;
        return STARSTRUCK_AUDIO_MENU_REDRAW;
    }
    /* The whole surround row toggles, not just the switch. */
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_OUTPUT_X, STARSTRUCK_AUDIO_MENU_SURROUND_Y - 4,
               STARSTRUCK_AUDIO_MENU_OUTPUT_WIDTH, 32U)) {
        if (s->surround_supported == 0U && s->surround_on == 0U)
            return STARSTRUCK_AUDIO_MENU_NOTHING;
        return changed(menu, backend,
            starstruck_audio_set_surround(backend, s->surround_on == 0U));
    }
    if (inside(x, y, STARSTRUCK_AUDIO_MENU_ADVANCED_X, STARSTRUCK_AUDIO_MENU_ADVANCED_Y,
               STARSTRUCK_AUDIO_MENU_ADVANCED_WIDTH, STARSTRUCK_AUDIO_MENU_ADVANCED_HEIGHT))
        return STARSTRUCK_AUDIO_MENU_ADVANCED;
    return STARSTRUCK_AUDIO_MENU_NOTHING;
}

int starstruck_audio_menu_drag(struct starstruck_audio_menu *menu,
                               const struct starstruck_audio_backend *backend,
                               int32_t x, int32_t y)
{
    (void)y;
    if (menu == 0 || menu->dragging == 0U)
        return STARSTRUCK_AUDIO_MENU_NOTHING;
    return set_volume_at(menu, backend, x);
}

void starstruck_audio_menu_release(struct starstruck_audio_menu *menu)
{
    if (menu != 0)
        menu->dragging = 0U;
}

/* ---- Drawing ---- */

uint32_t starstruck_audio_speaker_level(uint32_t volume, uint32_t muted)
{
    if (muted != 0U || volume == 0U)
        return 0U;
    if (volume <= 33U)
        return 1U;
    return volume <= 66U ? 2U : 3U;
}

void starstruck_audio_draw_speaker(struct starstruck_renderer2d *renderer,
                                   int32_t x, int32_t y, uint32_t rgb,
                                   uint32_t volume, uint32_t muted)
{
    uint32_t level = starstruck_audio_speaker_level(volume, muted), i;
    if (renderer == 0)
        return;
    /* The box, then the cone opening to the right. */
    starstruck_renderer2d_fill(renderer, x + 1, y + 5, 4U, 6U, rgb);
    for (i = 0U; i < 5U; ++i)
        starstruck_renderer2d_fill(renderer, x + 5 + (int32_t)i,
            y + 5 - (int32_t)i, 1U, 6U + 2U * i, rgb);
    if (muted != 0U) {
        for (i = 0U; i < 6U; ++i) {
            starstruck_renderer2d_fill(renderer, x + 12 + (int32_t)i,
                y + 5 + (int32_t)i, 2U, 1U, AUDIO_RED);
            starstruck_renderer2d_fill(renderer, x + 12 + (int32_t)i,
                y + 10 - (int32_t)i, 2U, 1U, AUDIO_RED);
        }
        return;
    }
    /* Waves: short bars that grow, one per third of the volume. */
    for (i = 0U; i < 3U; ++i)
        starstruck_renderer2d_blend(renderer, x + 12 + 3 * (int32_t)i,
            y + 6 - 2 * (int32_t)i, 2U, 4U + 4U * i, rgb,
            i < level ? 255U : 60U);
}

static void draw_microphone(struct starstruck_renderer2d *renderer,
                            int32_t x, int32_t y, uint32_t rgb, uint32_t muted)
{
    uint32_t i;
    starstruck_renderer2d_round_rect(renderer, x + 4, y, 6U, 10U, 3U, rgb, 255U);
    starstruck_renderer2d_fill(renderer, x + 1, y + 6, 1U, 3U, rgb);
    starstruck_renderer2d_fill(renderer, x + 12, y + 6, 1U, 3U, rgb);
    starstruck_renderer2d_fill(renderer, x + 2, y + 9, 10U, 1U, rgb);
    starstruck_renderer2d_fill(renderer, x + 6, y + 10, 2U, 3U, rgb);
    starstruck_renderer2d_fill(renderer, x + 3, y + 13, 8U, 1U, rgb);
    if (muted != 0U)
        for (i = 0U; i < 14U; ++i)
            starstruck_renderer2d_fill(renderer, x + (int32_t)i, y + (int32_t)i,
                2U, 1U, AUDIO_RED);
}

static uint32_t format_number(char *out, uint32_t value)
{
    char digits[4];
    uint32_t count = 0U, length = 0U;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count != 0U)
        out[length++] = digits[--count];
    out[length] = '\0';
    return length;
}

static void draw_switch(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint8_t on, uint8_t usable)
{
    uint32_t knob = STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT - 4U;
    uint32_t fill = on != 0U ? AUDIO_SWITCH_ON : AUDIO_SWITCH_OFF;
    starstruck_renderer2d_round_rect(renderer, x, y,
        STARSTRUCK_AUDIO_MENU_SWITCH_WIDTH, STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT,
        STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT / 2U, fill, usable != 0U ? 255U : 110U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1,
        STARSTRUCK_AUDIO_MENU_SWITCH_WIDTH - 2U, STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT / 2U,
        STARSTRUCK_AUDIO_MENU_SWITCH_HEIGHT / 4U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_round_rect(renderer,
        on != 0U ? x + (int32_t)(STARSTRUCK_AUDIO_MENU_SWITCH_WIDTH - knob) - 2 : x + 2,
        y + 2, knob, knob, knob / 2U, 0xFFFFFFU, usable != 0U ? 255U : 170U);
}

/* A white glass button behind a speaker or microphone. */
static void draw_icon_button(struct starstruck_renderer2d *renderer,
                             int32_t x, int32_t y, uint32_t size, uint8_t active)
{
    starstruck_renderer2d_round_rect(renderer, x, y, size, size, 7U,
        active != 0U ? 0xFCE4E3U : 0xFFFFFFU, 255U);
    starstruck_renderer2d_round_rect(renderer, x, y, size, size / 2U, 7U,
        0xFFFFFFU, 90U);
}

static void draw_picker(struct starstruck_renderer2d *renderer,
                        int32_t x, int32_t y, uint32_t width,
                        const struct starstruck_audio_device *device, uint8_t open)
{
    uint32_t i;
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT, 7U, 0xFFFFFFU, 255U);
    if (open != 0U)
        starstruck_renderer2d_round_rect(renderer, x, y, width, 2U, 1U,
            AUDIO_ACCENT, 255U);
    starstruck_renderer2d_text(renderer, x + 10, y + 10,
        device != 0 ? device->name : "No device", device != 0 ? AUDIO_INK : AUDIO_MUTED, 1U);
    /* A small arrow pointing down (up when the list is open). */
    for (i = 0U; i < 4U; ++i)
        starstruck_renderer2d_fill(renderer,
            x + (int32_t)width - 20 + (int32_t)i,
            y + (open != 0U ? 14 - (int32_t)i : 11 + (int32_t)i),
            8U - 2U * i, 1U, AUDIO_MUTED);
}

static void draw_list(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                      const struct starstruck_audio_snapshot *s, uint32_t direction)
{
    int32_t left, top;
    uint32_t width, count = s->count[direction], i;
    list_origin(direction, &left, &top, &width);
    if (count > STARSTRUCK_AUDIO_MAX_DEVICES)
        count = STARSTRUCK_AUDIO_MAX_DEVICES;
    if (count == 0U)
        return;
    left += x;
    top += y;
    starstruck_renderer2d_round_rect(renderer, left + 2, top + 4, width,
        count * (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP + 4U, 8U, 0x0A2440U, 60U);
    starstruck_renderer2d_round_rect(renderer, left, top, width,
        count * (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP + 4U, 8U, 0xFFFFFFU, 255U);
    for (i = 0U; i < count; ++i) {
        const struct starstruck_audio_device *device = &s->devices[direction][i];
        int32_t row = top + 2 + (int32_t)i * STARSTRUCK_AUDIO_MENU_LIST_STEP;
        if (device->is_default != 0U) {
            starstruck_renderer2d_round_rect(renderer, left + 4, row, width - 8U,
                (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP - 2U, 5U, 0xDCEBF6U, 255U);
            starstruck_renderer2d_round_rect(renderer, left + 6, row + 6,
                3U, (uint32_t)STARSTRUCK_AUDIO_MENU_LIST_STEP - 14U, 1U, AUDIO_ACCENT, 255U);
        }
        starstruck_renderer2d_text(renderer, left + 14, row + 7, device->name,
            device->enabled != 0U ? AUDIO_INK : AUDIO_SWITCH_OFF, 1U);
        if (device->enabled == 0U)
            starstruck_renderer2d_text(renderer,
                left + (int32_t)width - 60, row + 7, "Off", AUDIO_SWITCH_OFF, 1U);
    }
}

void starstruck_audio_menu_draw(struct starstruck_renderer2d *renderer,
                                int32_t x, int32_t y,
                                const struct starstruck_audio_menu *menu)
{
    const uint32_t width = STARSTRUCK_AUDIO_MENU_WIDTH;
    const uint32_t height = STARSTRUCK_AUDIO_MENU_HEIGHT;
    const struct starstruck_audio_snapshot *s;
    uint32_t i, volume, knob_x, filled;
    uint8_t muted;
    char number[8];
    if (renderer == 0 || menu == 0)
        return;
    s = &menu->snapshot;
    volume = s->volume[STARSTRUCK_AUDIO_OUTPUT] > 100U ? 100U :
        s->volume[STARSTRUCK_AUDIO_OUTPUT];
    muted = s->muted[STARSTRUCK_AUDIO_OUTPUT];

    /* Glass panel, built like the start menu's. */
    starstruck_renderer2d_round_rect(renderer, x + 5, y + 8, width, height, 16U,
        0x0A2440U, 90U);
    starstruck_renderer2d_frost(renderer, x, y, width, height, 6U);
    starstruck_renderer2d_round_rect(renderer, x, y, width, height, 14U, 0x7FB8E0U, 120U);
    for (i = 0U; i < 24U; ++i)
        starstruck_renderer2d_blend(renderer, x + 8, y + 3 + (int32_t)i,
            width - 16U, 1U, 0xFFFFFFU, (uint8_t)(70U * (24U - i) / 24U));
    starstruck_renderer2d_round_rect(renderer, x + 2, y + 2, width - 4U, 2U, 1U,
        0xFFFFFFU, 210U);
    starstruck_renderer2d_text(renderer, x + 16, y + 12, "Sound", 0xFFFFFFU, 1U);
    if (s->sample_data != 0U) {
        starstruck_renderer2d_round_rect(renderer, x + (int32_t)width - 102, y + 8,
            88U, 15U, 7U, 0xFFF1D6U, 235U);
        starstruck_renderer2d_text(renderer, x + (int32_t)width - 95, y + 12,
            "Sample data", AUDIO_AMBER, 1U);
    }
    starstruck_renderer2d_round_rect(renderer, x + 8, y + 30, width - 16U,
        height - 38U, 10U, AUDIO_PANE, 240U);

    /* Volume: mute button, slider, number. */
    draw_icon_button(renderer, x + STARSTRUCK_AUDIO_MENU_MUTE_X,
        y + STARSTRUCK_AUDIO_MENU_MUTE_Y, STARSTRUCK_AUDIO_MENU_BUTTON, muted);
    starstruck_audio_draw_speaker(renderer, x + STARSTRUCK_AUDIO_MENU_MUTE_X + 4,
        y + STARSTRUCK_AUDIO_MENU_MUTE_Y + 6, AUDIO_INK, volume, muted);
    starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_AUDIO_MENU_SLIDER_X,
        y + STARSTRUCK_AUDIO_MENU_SLIDER_Y + 11, STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH, 6U, 3U,
        AUDIO_TRACK, 255U);
    filled = volume * STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH / 100U;
    if (filled != 0U)
        starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_AUDIO_MENU_SLIDER_X,
            y + STARSTRUCK_AUDIO_MENU_SLIDER_Y + 11, filled < 6U ? 6U : filled, 6U, 3U,
            muted != 0U ? AUDIO_SWITCH_OFF : AUDIO_SWITCH_ON, 255U);
    knob_x = (uint32_t)STARSTRUCK_AUDIO_MENU_SLIDER_X + filled;
    starstruck_renderer2d_round_rect(renderer, x + (int32_t)knob_x - 7,
        y + STARSTRUCK_AUDIO_MENU_SLIDER_Y + 7, 14U, 14U, 7U, 0x9DB6C9U, 255U);
    starstruck_renderer2d_round_rect(renderer, x + (int32_t)knob_x - 6,
        y + STARSTRUCK_AUDIO_MENU_SLIDER_Y + 8, 12U, 12U, 6U, 0xFFFFFFU, 255U);
    (void)format_number(number, volume);
    starstruck_renderer2d_text(renderer,
        x + STARSTRUCK_AUDIO_MENU_SLIDER_X + (int32_t)STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH + 12,
        y + STARSTRUCK_AUDIO_MENU_SLIDER_Y + 11, muted != 0U ? "Off" : number,
        AUDIO_INK, 1U);
    starstruck_renderer2d_blend(renderer, x + 16, y + 76, width - 32U, 1U, 0x9FC3DCU, 120U);

    /* Output and input pickers. */
    starstruck_renderer2d_text(renderer, x + 18, y + 84, "Output", AUDIO_MUTED, 1U);
    draw_picker(renderer, x + STARSTRUCK_AUDIO_MENU_OUTPUT_X,
        y + STARSTRUCK_AUDIO_MENU_OUTPUT_Y, STARSTRUCK_AUDIO_MENU_OUTPUT_WIDTH,
        starstruck_audio_default_device(s, STARSTRUCK_AUDIO_OUTPUT),
        menu->list == 1U + STARSTRUCK_AUDIO_OUTPUT);
    starstruck_renderer2d_text(renderer, x + 18, y + 130, "Input", AUDIO_MUTED, 1U);
    draw_icon_button(renderer, x + STARSTRUCK_AUDIO_MENU_MIC_X,
        y + STARSTRUCK_AUDIO_MENU_INPUT_Y, STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT,
        s->muted[STARSTRUCK_AUDIO_INPUT]);
    draw_microphone(renderer, x + STARSTRUCK_AUDIO_MENU_MIC_X + 6,
        y + STARSTRUCK_AUDIO_MENU_INPUT_Y + 6, AUDIO_INK, s->muted[STARSTRUCK_AUDIO_INPUT]);
    draw_picker(renderer, x + STARSTRUCK_AUDIO_MENU_INPUT_X,
        y + STARSTRUCK_AUDIO_MENU_INPUT_Y, STARSTRUCK_AUDIO_MENU_INPUT_WIDTH,
        starstruck_audio_default_device(s, STARSTRUCK_AUDIO_INPUT),
        menu->list == 1U + STARSTRUCK_AUDIO_INPUT);
    starstruck_renderer2d_blend(renderer, x + 16, y + 176, width - 32U, 1U, 0x9FC3DCU, 120U);

    /* Virtual surround. */
    starstruck_renderer2d_text(renderer, x + 18, y + STARSTRUCK_AUDIO_MENU_SURROUND_Y + 2,
        "Virtual surround",
        s->surround_supported != 0U ? AUDIO_INK : AUDIO_MUTED, 1U);
    starstruck_renderer2d_text(renderer, x + 18, y + STARSTRUCK_AUDIO_MENU_SURROUND_Y + 14,
        s->surround_supported != 0U ? "7.1 sound in headphones" :
            "Pick headphones to use it", AUDIO_MUTED, 1U);
    draw_switch(renderer, x + STARSTRUCK_AUDIO_MENU_SWITCH_X,
        y + STARSTRUCK_AUDIO_MENU_SURROUND_Y, s->surround_on, s->surround_supported);
    starstruck_renderer2d_blend(renderer, x + 16, y + 216, width - 32U, 1U, 0x9FC3DCU, 120U);

    /* Advanced link and the honest notes along the bottom. */
    starstruck_renderer2d_text(renderer, x + STARSTRUCK_AUDIO_MENU_ADVANCED_X + 2,
        y + STARSTRUCK_AUDIO_MENU_ADVANCED_Y + 6, "Advanced sound settings",
        AUDIO_ACCENT, 1U);
    starstruck_renderer2d_blend(renderer, x + STARSTRUCK_AUDIO_MENU_ADVANCED_X + 2,
        y + STARSTRUCK_AUDIO_MENU_ADVANCED_Y + 15, 138U, 1U, AUDIO_ACCENT, 150U);
    if (menu->refused != 0U)
        starstruck_renderer2d_text(renderer, x + 18, y + (int32_t)height - 18,
            "Could not change this", AUDIO_RED, 1U);
    else if (s->sample_data != 0U)
        starstruck_renderer2d_text(renderer, x + 18, y + (int32_t)height - 18,
            "Sample devices - no sound driver yet", AUDIO_AMBER, 1U);

    /* A dropped-down list goes last, over everything under it. */
    if (menu->list != STARSTRUCK_AUDIO_MENU_LIST_NONE &&
        menu->list <= STARSTRUCK_AUDIO_DIRECTIONS)
        draw_list(renderer, x, y, s, (uint32_t)menu->list - 1U);
}

void starstruck_audio_draw_tray_button(struct starstruck_renderer2d *renderer,
                                       int32_t x, int32_t y, uint32_t size,
                                       uint32_t hover, uint32_t open,
                                       uint32_t volume, uint32_t muted)
{
    if (renderer == 0 || size < 20U)
        return;
    /* Divider: a dark line with a light one beside it, like etched glass. */
    starstruck_renderer2d_blend(renderer, x - 7, y + 4, 1U, size - 8U,
        0x0A2440U, 60U);
    starstruck_renderer2d_blend(renderer, x - 6, y + 4, 1U, size - 8U,
        0xFFFFFFU, 70U);
    if (open != 0U)
        starstruck_renderer2d_round_rect(renderer, x - 2, y - 2, size + 4U,
            size + 4U, 8U, 0xFFFFFFU, 70U);
    else if (hover != 0U)
        starstruck_renderer2d_round_rect(renderer, x - 2, y - 2, size + 4U,
            size + 4U, 8U, 0xFFFFFFU, 46U);
    starstruck_audio_draw_speaker(renderer, x + (int32_t)(size - 20U) / 2,
        y + (int32_t)(size - 16U) / 2, 0xFFFFFFU, volume, muted);
}
