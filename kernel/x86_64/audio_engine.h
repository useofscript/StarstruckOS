#ifndef STARSTRUCK_X86_64_AUDIO_ENGINE_H
#define STARSTRUCK_X86_64_AUDIO_ENGINE_H

#include <stdint.h>

/*
 * The real sound backend for the audio menu (docs/architecture/audio.md).
 * Implemented in Rust (rust/kernel/src/audio/engine.rs). The kernel owns one
 * engine; its contents are private to Rust, so C only reserves the space.
 * Size and alignment must match ENGINE_BYTES and ENGINE_ALIGN in Rust.
 *
 * Wiring it to the desktop is one call: after
 *     starstruck_audio_engine_init(&engine);
 *     starstruck_audio_engine_attach(&engine, &backend);
 * the `struct starstruck_audio_backend` from audio_source.h talks to the
 * engine instead of the placeholder. Both calls return 1 when done, 0 for a
 * null pointer.
 */

#define STARSTRUCK_AUDIO_ENGINE_BYTES 1216U

struct starstruck_audio_engine {
    _Alignas(8) uint8_t opaque[STARSTRUCK_AUDIO_ENGINE_BYTES];
};

_Static_assert(sizeof(struct starstruck_audio_engine) == STARSTRUCK_AUDIO_ENGINE_BYTES,
               "audio engine size must match Rust");
_Static_assert(_Alignof(struct starstruck_audio_engine) == 8,
               "audio engine alignment must match Rust");

struct starstruck_audio_backend;

int starstruck_audio_engine_init(struct starstruck_audio_engine *engine);
int starstruck_audio_engine_attach(struct starstruck_audio_engine *engine,
                                   struct starstruck_audio_backend *backend);

#endif
