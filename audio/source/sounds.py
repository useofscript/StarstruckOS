"""StarstruckOS system sounds. Run: python3 sounds.py OUTDIR."""
import sys, os
import numpy as np
from scipy.io import wavfile
from guitar import *
from compose3 import gswell, octave_up


def buf(sec):
    return np.zeros(int(sec * SR))


def note(b, nm, t, vel=0.7, dur=None, sustain=0.9993, warmth=0.5, mute=False):
    d = dur or (len(b) / SR - t)
    place(b, epluck(n(nm), d, sustain=sustain, warmth=warmth, vel=vel, mute=mute), t)


def chime(b, nm, t, vel=0.5, dur=None):
    d = dur or (len(b) / SR - t)
    place(b, pluck(n(nm), d, decay=0.9992, bright=0.3, vel=vel, harmonic=True), t)


def space(x, verb=1.2, vmix=0.22, chorus_mix=0.35, delay=None, gain=1.6, fade=0.15,
          shimmer=0.0):
    st = chorus(electric_amp(x, gain=gain, clean_blend=0.5), rate=0.5, depth_ms=2.0,
                mix=chorus_mix)
    if delay:
        st = pingpong(st, delay[0], delay[1], fb=0.3, mix=0.2, tone=3000)
    ir = make_ir(verb, predelay=0.012, damp=6500, seed=5)
    wet = reverb(st, ir, mix=1.0)
    if shimmer:
        up = np.stack([octave_up(wet[:, 0]), octave_up(wet[:, 1])], 1)
        wet = wet + shimmer * hp(up.T, 600).T
    st = (1 - vmix) * st + vmix * wet
    return finish(st, fade_out=fade, fade_in=0.002)


def device_added():
    b = buf(1.0); chime(b, "A5", 0.0, 0.6); chime(b, "D6", 0.11, 0.7)
    note(b, "D4", 0.11, 0.25, warmth=0.4)
    return space(b, verb=1.0, shimmer=0.2, fade=0.35)


def device_removed():
    b = buf(1.0); chime(b, "D6", 0.0, 0.7); chime(b, "A5", 0.11, 0.6)
    note(b, "A3", 0.11, 0.25, warmth=0.4)
    return space(b, verb=1.0, shimmer=0.1, fade=0.35)


def device_failed():
    b = buf(1.0); chime(b, "A5", 0.0, 0.6); chime(b, "G#5", 0.12, 0.6)
    note(b, "D#3", 0.12, 0.35, warmth=0.4)
    return space(b, verb=0.9, fade=0.35)


def error():
    b = buf(0.9)
    for t in (0.0, 0.13):
        for nm in ("D3", "G#3"):
            note(b, nm, t, 0.8, dur=0.5, mute=True, warmth=0.35)
    note(b, "D2", 0.13, 0.5, dur=0.7, sustain=0.9985, warmth=0.3)
    return space(b, verb=0.8, vmix=0.15, gain=2.6, fade=0.3)


def warning():
    b = buf(1.1)
    note(b, "A4", 0.0, 0.7, dur=0.25, sustain=0.996)
    s = epluck(n("A4"), 0.9, sustain=0.9993, warmth=0.5, vel=0.75)
    place(b, vibrato(s, 0.08, rate=6, depth_cents=20, ramp=0.15), 0.16)
    note(b, "D3", 0.16, 0.3, warmth=0.35)
    return space(b, verb=1.0, fade=0.4)


def notification():
    b = buf(1.2); chime(b, "E6", 0.0, 0.6); note(b, "F#4", 0.0, 0.3, warmth=0.4)
    return space(b, verb=1.3, shimmer=0.25, fade=0.5)


def message_new():
    b = buf(1.0); note(b, "F#5", 0.0, 0.6, warmth=0.55); note(b, "A5", 0.09, 0.65, warmth=0.55)
    chime(b, "A6", 0.09, 0.25)
    return space(b, verb=1.0, delay=(0.12, 0.18), fade=0.4)


def complete():
    b = buf(1.4)
    for i, nm in enumerate(["D5", "F#5", "A5"]):
        note(b, nm, i * 0.075, 0.6, warmth=0.55)
    chime(b, "D6", 0.225, 0.55)
    return space(b, verb=1.2, shimmer=0.25, fade=0.55)


def battery_low():
    b = buf(1.6)
    for i, nm in enumerate(["D5", "A4", "F#4"]):
        note(b, nm, i * 0.22, 0.55 - i * 0.07, warmth=0.4)
    return space(b, verb=1.3, fade=0.6)


def volume_change():
    b = buf(0.18); note(b, "A5", 0.0, 0.6, dur=0.18, sustain=0.99, warmth=0.45)
    return space(b, verb=0.4, vmix=0.08, chorus_mix=0.15, fade=0.08)


def screenshot():
    b = buf(0.45)
    for t, chord in ((0.0, ["D4", "A4", "D5"]), (0.07, ["E4", "A4", "E5"])):
        for i, nm in enumerate(chord):
            note(b, nm, t + i * 0.006, 0.7, dur=0.3, mute=True, warmth=0.6)
    return space(b, verb=0.5, vmix=0.12, fade=0.12)


def trash_empty():
    b = buf(0.9)
    for i, nm in enumerate(["A4", "F#4", "D4", "A3"]):
        note(b, nm, i * 0.012, 0.6, dur=0.5, mute=True, warmth=0.5)
    st = space(b, verb=0.8, vmix=0.18, fade=0.3)
    m = int(0.6 * SR); t = np.arange(m) / SR
    nz = lp(hp(rng.standard_normal(m), 400), 3000) * np.exp(-t * 6) * 0.05
    st[int(0.05 * SR):int(0.05 * SR) + m] += nz[:, None]
    return st


def bell():
    b = buf(0.6); chime(b, "A5", 0.0, 0.7); note(b, "A4", 0.0, 0.35, warmth=0.5)
    return space(b, verb=0.7, fade=0.25)


def shutdown():
    T = 2.8; total = int(T * SR); g = np.zeros(total)
    for t, nm in ((0.0, "C#5"), (0.35, "A4"), (0.7, "E4")):
        g += gswell(n(nm), t, total, T - t, rise=0.3, vel=0.55, warmth=0.45)
    for i, nm in enumerate(["D3", "A3", "F#4"]):
        g += gswell(n(nm), 1.0 + i * 0.05, total, T - 1.0, rise=0.6, vel=0.5, warmth=0.4)
    st = space(g, verb=2.5, vmix=0.35, chorus_mix=0.45, delay=(0.38, 0.57), shimmer=0.3,
               fade=0.05)
    t = np.arange(total) / SR
    dr = np.sin(2 * np.pi * midi_hz(n("D2")) * t) * np.clip((t - 0.8) / 0.6, 0, 1) * 0.06
    st += dr[:, None]
    p = np.clip((t - 1.2) / (T - 1.2), 0, 1)
    st *= (10 ** (-14 * p ** 2 / 20) * np.cos(p * np.pi / 2) ** 0.3)[:, None]
    return st


SOUNDS = {
    "device-added": (device_added, 0.45),
    "device-removed": (device_removed, 0.45),
    "device-added-failure": (device_failed, 0.45),
    "dialog-error": (error, 0.55),
    "dialog-warning": (warning, 0.5),
    "dialog-information": (notification, 0.4),
    "message-new-instant": (message_new, 0.4),
    "complete": (complete, 0.45),
    "battery-low": (battery_low, 0.45),
    "audio-volume-change": (volume_change, 0.3),
    "screen-capture": (screenshot, 0.4),
    "trash-empty": (trash_empty, 0.4),
    "bell": (bell, 0.4),
    "desktop-logout": (shutdown, 0.45),
}

if __name__ == "__main__":
    out = sys.argv[1]; os.makedirs(out, exist_ok=True)
    for name, (fn, peak) in SOUNDS.items():
        st = fn()
        st = st / (np.max(np.abs(st)) + 1e-9) * peak
        wavfile.write(f"{out}/{name}.wav", SR, st.astype(np.float32))
        print(f"{name:24s} {len(st)/SR:.2f}s")
