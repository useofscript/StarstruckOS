#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "audio_engine.h"
#include "audio_source.h"

/*
 * Plugs the Rust audio engine into the audio menu's interface, the same way
 * kernel.c will, and drives it through the menu's own calls. With no driver
 * running yet the engine has no devices, so this checks the wiring and the
 * rules that hold without hardware.
 */
int main(void)
{
    static struct starstruck_audio_engine engine;
    struct starstruck_audio_backend backend;
    struct starstruck_audio_snapshot snap;
    struct starstruck_audio_driver_info info;
    uint32_t generation;

    assert(!starstruck_audio_engine_init(0));
    assert(starstruck_audio_engine_init(&engine));
    assert(!starstruck_audio_engine_attach(&engine, 0));
    assert(!starstruck_audio_engine_attach(0, &backend));
    memset(&backend, 0, sizeof(backend));
    assert(starstruck_audio_engine_attach(&engine, &backend));
    assert(backend.context == &engine);
    assert(backend.snapshot && backend.set_volume && backend.set_mute);
    assert(backend.set_default && backend.set_surround && backend.driver_info);
    assert(backend.set_enabled && backend.restart_driver);

    /* Real data, not the placeholder's samples, and no devices yet. */
    assert(starstruck_audio_snapshot(&backend, &snap));
    assert(snap.sample_data == 0U);
    assert(snap.count[STARSTRUCK_AUDIO_OUTPUT] == 0U);
    assert(snap.count[STARSTRUCK_AUDIO_INPUT] == 0U);
    assert(snap.volume[STARSTRUCK_AUDIO_OUTPUT] == 50U);
    assert(snap.surround_supported == 0U && snap.surround_on == 0U);
    generation = snap.generation;

    /* Volume and mute work with no device, and each change is counted. */
    assert(starstruck_audio_set_volume(&backend, STARSTRUCK_AUDIO_OUTPUT, 80U));
    assert(starstruck_audio_set_mute(&backend, STARSTRUCK_AUDIO_INPUT, 1U));
    assert(starstruck_audio_snapshot(&backend, &snap));
    assert(snap.volume[STARSTRUCK_AUDIO_OUTPUT] == 80U);
    assert(snap.muted[STARSTRUCK_AUDIO_INPUT] == 1U);
    assert(snap.generation == generation + 2U);

    /* The engine also refuses bad values when called directly. */
    assert(!backend.set_volume(backend.context, STARSTRUCK_AUDIO_OUTPUT, 101U));
    assert(!backend.set_volume(backend.context, 2U, 10U));

    /* Nothing to pick, no headphones for surround, no driver to show. */
    assert(!starstruck_audio_set_default(&backend, STARSTRUCK_AUDIO_OUTPUT, 1U));
    assert(!starstruck_audio_set_surround(&backend, 1U));
    assert(starstruck_audio_set_surround(&backend, 0U));
    assert(!starstruck_audio_driver_info(&backend, 1U, &info));
    assert(!starstruck_audio_set_enabled(&backend, 1U, 0U));
    assert(!starstruck_audio_restart_driver(&backend, 1U));

    puts("x86-64 audio engine tests passed.");
    return 0;
}
