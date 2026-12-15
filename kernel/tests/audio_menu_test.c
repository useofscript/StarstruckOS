#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_menu.h"

#define SCREEN_W 640U
#define SCREEN_H 480U

static int press(struct starstruck_audio_menu *menu,
                 const struct starstruck_audio_backend *backend, int32_t x, int32_t y)
{
    int result = starstruck_audio_menu_press(menu, backend, x, y);
    starstruck_audio_menu_release(menu);
    return result;
}

static int refuse_everything(void *context, uint32_t a, uint32_t b)
{
    (void)context; (void)a; (void)b;
    return 0;
}

int main(void)
{
    struct starstruck_audio_placeholder placeholder;
    struct starstruck_audio_backend backend;
    struct starstruck_audio_snapshot snap;
    struct starstruck_audio_driver_info info;
    struct starstruck_audio_menu menu;
    const struct starstruck_audio_device *device;
    uint32_t generation;

    /* The placeholder: sample devices, clearly marked, sensible defaults. */
    memset(&backend, 0, sizeof(backend));
    starstruck_audio_placeholder_init(&placeholder, &backend);
    assert(starstruck_audio_snapshot(&backend, &snap));
    assert(snap.sample_data == 1U);
    assert(snap.count[STARSTRUCK_AUDIO_OUTPUT] == 3U);
    assert(snap.count[STARSTRUCK_AUDIO_INPUT] == 2U);
    assert(snap.volume[STARSTRUCK_AUDIO_OUTPUT] == 60U);
    assert(snap.surround_on == 0U && snap.surround_supported == 0U);
    device = starstruck_audio_default_device(&snap, STARSTRUCK_AUDIO_OUTPUT);
    assert(device != 0 && strcmp(device->name, "SPEAKERS") == 0);
    device = starstruck_audio_default_device(&snap, STARSTRUCK_AUDIO_INPUT);
    assert(device != 0 && strcmp(device->name, "BUILT-IN MICROPHONE") == 0);
    assert(sizeof(struct starstruck_audio_menu) < 1024U);

    /* Surround needs headphones; picking speakers again turns it off. */
    assert(!starstruck_audio_set_surround(&backend, 1U));
    assert(starstruck_audio_set_default(&backend, STARSTRUCK_AUDIO_OUTPUT, 2U));
    assert(starstruck_audio_set_surround(&backend, 1U));
    assert(starstruck_audio_set_default(&backend, STARSTRUCK_AUDIO_OUTPUT, 1U));
    assert(starstruck_audio_snapshot(&backend, &snap));
    assert(snap.surround_on == 0U && snap.surround_supported == 0U);
    /* An input id is not an output; bad values are refused. */
    assert(!starstruck_audio_set_default(&backend, STARSTRUCK_AUDIO_OUTPUT, 11U));
    assert(!starstruck_audio_set_volume(&backend, STARSTRUCK_AUDIO_OUTPUT, 101U));
    assert(!starstruck_audio_set_volume(&backend, 2U, 50U));
    assert(!starstruck_audio_set_volume(0, STARSTRUCK_AUDIO_OUTPUT, 50U));
    /* Driver info and device switches. */
    assert(starstruck_audio_driver_info(&backend, 3U, &info));
    assert(strcmp(info.bus, "HDMI") == 0 && info.sample_rate == 48000U);
    assert(info.status == STARSTRUCK_AUDIO_DRIVER_WORKING);
    assert(!starstruck_audio_driver_info(&backend, 99U, &info));
    assert(!starstruck_audio_set_enabled(&backend, 1U, 0U));  /* the default */
    assert(starstruck_audio_set_enabled(&backend, 3U, 0U));
    assert(starstruck_audio_driver_info(&backend, 3U, &info));
    assert(info.status == STARSTRUCK_AUDIO_DRIVER_NOT_STARTED);
    assert(!starstruck_audio_set_default(&backend, STARSTRUCK_AUDIO_OUTPUT, 3U));
    assert(starstruck_audio_set_enabled(&backend, 3U, 1U));
    assert(starstruck_audio_restart_driver(&backend, 3U));
    assert(!starstruck_audio_restart_driver(&backend, 99U));

    /* The menu reads the state when it opens. */
    starstruck_audio_menu_init(&menu);
    starstruck_audio_menu_open(&menu, &backend);
    assert(menu.snapshot.count[STARSTRUCK_AUDIO_OUTPUT] == 3U);
    assert(starstruck_audio_menu_refresh(&menu, &backend) == 0);

    /* Slider: a press sets the volume where it lands; dragging follows. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_SLIDER_X,
                 STARSTRUCK_AUDIO_MENU_SLIDER_Y + 10) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.volume[STARSTRUCK_AUDIO_OUTPUT] == 0U);
    assert(starstruck_audio_menu_press(&menu, &backend,
           STARSTRUCK_AUDIO_MENU_SLIDER_X + (int32_t)STARSTRUCK_AUDIO_MENU_SLIDER_WIDTH / 2,
           STARSTRUCK_AUDIO_MENU_SLIDER_Y + 10) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.volume[STARSTRUCK_AUDIO_OUTPUT] == 50U);
    assert(starstruck_audio_menu_drag(&menu, &backend, 1000, 0) ==
           STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.volume[STARSTRUCK_AUDIO_OUTPUT] == 100U);
    assert(starstruck_audio_menu_drag(&menu, &backend, 1000, 0) ==
           STARSTRUCK_AUDIO_MENU_NOTHING);
    starstruck_audio_menu_release(&menu);
    assert(starstruck_audio_menu_drag(&menu, &backend, 0, 0) ==
           STARSTRUCK_AUDIO_MENU_NOTHING);
    assert(menu.snapshot.volume[STARSTRUCK_AUDIO_OUTPUT] == 100U);

    /* Mute button; moving the slider unmutes. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_MUTE_X + 4,
                 STARSTRUCK_AUDIO_MENU_MUTE_Y + 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.muted[STARSTRUCK_AUDIO_OUTPUT] == 1U);
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_SLIDER_X + 94,
                 STARSTRUCK_AUDIO_MENU_SLIDER_Y + 10) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.muted[STARSTRUCK_AUDIO_OUTPUT] == 0U);
    assert(starstruck_audio_speaker_level(0U, 0U) == 0U);
    assert(starstruck_audio_speaker_level(20U, 0U) == 1U);
    assert(starstruck_audio_speaker_level(50U, 0U) == 2U);
    assert(starstruck_audio_speaker_level(100U, 0U) == 3U);
    assert(starstruck_audio_speaker_level(100U, 1U) == 0U);

    /* Output list: open it, pick headphones, and surround becomes usable. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_OUTPUT_X + 20,
                 STARSTRUCK_AUDIO_MENU_OUTPUT_Y + 5) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.list == 1U + STARSTRUCK_AUDIO_OUTPUT);
    generation = menu.snapshot.generation;
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_OUTPUT_X + 20,
                 STARSTRUCK_AUDIO_MENU_OUTPUT_Y + (int32_t)STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT +
                 2 + STARSTRUCK_AUDIO_MENU_LIST_STEP + 5) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.list == STARSTRUCK_AUDIO_MENU_LIST_NONE);
    assert(menu.snapshot.generation != generation);
    device = starstruck_audio_default_device(&menu.snapshot, STARSTRUCK_AUDIO_OUTPUT);
    assert(device != 0 && device->id == 2U);
    assert(menu.snapshot.surround_supported == 1U);
    /* A press outside an open list only closes it. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_OUTPUT_X + 20,
                 STARSTRUCK_AUDIO_MENU_OUTPUT_Y + 5) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(press(&menu, &backend, 4, 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.list == STARSTRUCK_AUDIO_MENU_LIST_NONE);

    /* Surround row toggles. */
    assert(press(&menu, &backend, 40, STARSTRUCK_AUDIO_MENU_SURROUND_Y + 4) ==
           STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.surround_on == 1U);
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_SWITCH_X + 4,
                 STARSTRUCK_AUDIO_MENU_SURROUND_Y + 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.surround_on == 0U);

    /* Input: mic mute and the input list. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_MIC_X + 4,
                 STARSTRUCK_AUDIO_MENU_INPUT_Y + 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.snapshot.muted[STARSTRUCK_AUDIO_INPUT] == 1U);
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_INPUT_X + 20,
                 STARSTRUCK_AUDIO_MENU_INPUT_Y + 5) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.list == 1U + STARSTRUCK_AUDIO_INPUT);
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_INPUT_X + 20,
                 STARSTRUCK_AUDIO_MENU_INPUT_Y + (int32_t)STARSTRUCK_AUDIO_MENU_PICKER_HEIGHT +
                 2 + STARSTRUCK_AUDIO_MENU_LIST_STEP + 5) == STARSTRUCK_AUDIO_MENU_REDRAW);
    device = starstruck_audio_default_device(&menu.snapshot, STARSTRUCK_AUDIO_INPUT);
    assert(device != 0 && device->id == 12U);

    /* The Advanced link asks the desktop to open Settings > Sound. */
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_ADVANCED_X + 10,
                 STARSTRUCK_AUDIO_MENU_ADVANCED_Y + 5) == STARSTRUCK_AUDIO_MENU_ADVANCED);
    /* Outside the menu, and empty space inside it, do nothing. */
    assert(press(&menu, &backend, -1, 10) == STARSTRUCK_AUDIO_MENU_NOTHING);
    assert(press(&menu, &backend, 10, (int32_t)STARSTRUCK_AUDIO_MENU_HEIGHT) ==
           STARSTRUCK_AUDIO_MENU_NOTHING);
    assert(press(&menu, &backend, 4, 4) == STARSTRUCK_AUDIO_MENU_NOTHING);

    /* A refused change is shown, and a backend with no calls is harmless. */
    backend.set_mute = refuse_everything;
    assert(press(&menu, &backend, STARSTRUCK_AUDIO_MENU_MUTE_X + 4,
                 STARSTRUCK_AUDIO_MENU_MUTE_Y + 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
    assert(menu.refused == 1U);
    {
        struct starstruck_audio_backend empty;
        struct starstruck_audio_menu other;
        memset(&empty, 0, sizeof(empty));
        starstruck_audio_menu_init(&other);
        starstruck_audio_menu_open(&other, &empty);
        assert(other.snapshot.count[STARSTRUCK_AUDIO_OUTPUT] == 0U);
        assert(press(&other, &empty, STARSTRUCK_AUDIO_MENU_OUTPUT_X + 20,
                     STARSTRUCK_AUDIO_MENU_OUTPUT_Y + 5) == STARSTRUCK_AUDIO_MENU_NOTHING);
        assert(press(&other, &empty, STARSTRUCK_AUDIO_MENU_MUTE_X + 4,
                     STARSTRUCK_AUDIO_MENU_MUTE_Y + 4) == STARSTRUCK_AUDIO_MENU_REDRAW);
        assert(other.refused == 1U);
        assert(starstruck_audio_menu_press(0, &empty, 1, 1) == STARSTRUCK_AUDIO_MENU_NOTHING);
    }

    /* Drawing stays inside the menu (plus its shadow) and with a list open. */
    {
        struct starstruck_framebuffer_info fb = {0xE0000000ULL,
            (uint64_t)SCREEN_W * SCREEN_H * 4U, SCREEN_W, SCREEN_H, SCREEN_W,
            STARSTRUCK_PIXEL_FORMAT_BGRX8, 0, 0, 0, 0};
        struct starstruck_renderer2d renderer;
        uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, 4U);
        const int32_t mx = 100, my = 100;
        uint32_t x, y, painted = 0U;
        assert(pixels != 0);
        assert(starstruck_renderer2d_init(&renderer, pixels, fb.byte_size, &fb));
        menu.list = 1U + STARSTRUCK_AUDIO_OUTPUT;
        starstruck_audio_menu_draw(&renderer, mx, my, &menu);
        for (y = 0U; y < SCREEN_H; ++y)
            for (x = 0U; x < SCREEN_W; ++x)
                if (pixels[y * SCREEN_W + x] != 0U) {
                    assert((int32_t)x >= mx && (int32_t)y >= my);
                    assert(x < (uint32_t)mx + STARSTRUCK_AUDIO_MENU_WIDTH + 6U);
                    assert(y < (uint32_t)my + STARSTRUCK_AUDIO_MENU_HEIGHT + 9U);
                    ++painted;
                }
        assert(painted > 1000U);
        starstruck_audio_draw_speaker(&renderer, 0, 0, 0xFFFFFFU, 50U, 0U);
        starstruck_audio_draw_speaker(&renderer, 0, 20, 0xFFFFFFU, 50U, 1U);
        /* The taskbar button draws only around its own square. */
        for (y = 0U; y < SCREEN_H * SCREEN_W; ++y)
            pixels[y] = 0U;
        starstruck_audio_draw_tray_button(&renderer, 300, 300, 28U, 1U, 1U, 60U, 0U);
        painted = 0U;
        for (y = 0U; y < SCREEN_H; ++y)
            for (x = 0U; x < SCREEN_W; ++x)
                if (pixels[y * SCREEN_W + x] != 0U) {
                    assert(x >= 293U && x < 330U && y >= 298U && y < 330U);
                    ++painted;
                }
        assert(painted > 100U);
        starstruck_audio_draw_tray_button(0, 0, 0, 28U, 0U, 0U, 0U, 0U);
        starstruck_audio_draw_tray_button(&renderer, 0, 0, 10U, 0U, 0U, 0U, 0U);
        starstruck_audio_menu_draw(0, 0, 0, &menu);
        starstruck_audio_menu_draw(&renderer, 0, 0, 0);
        free(pixels);
    }

    puts("x86-64 audio menu tests passed");
    return 0;
}
