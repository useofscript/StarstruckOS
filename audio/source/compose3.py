"""StarstruckOS startup sound compositions. Run: python3 compose3.py OUTDIR."""
import sys, os
import numpy as np
from scipy.io import wavfile
from scipy.signal import butter, sosfilt
from guitar import *


def gswell(midi, start, total, dur, rise=0.6, vel=0.7, warmth=0.4, sustain=0.99965):
    s = epluck(midi, dur, sustain=sustain, warmth=warmth, vel=1.0)
    t = np.arange(len(s)) / SR
    env = (1 - np.exp(-t / (rise / 3))) ** 2
    buf = np.zeros(total)
    place(buf, s * env * vel, start)
    return buf


def octave_up(x, grain=2048):
    hop = grain // 4
    w = np.hanning(grain)
    out = np.zeros(len(x))
    for i in range(0, len(x) - 2 * grain, hop):
        g = x[i:i + 2 * grain:2] * w
        out[i:i + grain] += g
    return out / 2


def shimmer_verb(st, seconds, mix=0.45, shim=0.35):
    ir = make_ir(seconds, predelay=0.04, damp=7000, seed=11)
    wet = reverb(st, ir, mix=1.0)
    up = np.stack([octave_up(wet[:, 0]), octave_up(wet[:, 1])], 1)
    up = hp(up.T, 600).T
    up = reverb(up, ir, mix=1.0)
    return (1 - mix) * st + mix * (wet + shim * up)


def whoosh(start, length, total, level=0.05, f0=150, f1=2500):
    m = int(length * SR)
    noise = rng.standard_normal(m)
    out = np.zeros(m)
    zi = None
    for b in range(0, m, 1024):
        p = b / m
        fc = f0 * (f1 / f0) ** np.sin(np.pi * p * 0.9)
        sos = butter(2, [fc * 0.6, fc * 1.4], "band", fs=SR, output="sos")
        if zi is None:
            zi = np.zeros((sos.shape[0], 2))
        out[b:b + 1024], zi = sosfilt(sos, noise[b:b + 1024], zi=zi)
    env = np.sin(np.pi * np.linspace(0, 1, m)) ** 2
    buf = np.zeros(total)
    place(buf, out * env * level, start)
    return buf


def drone(start, length, midi, total, level=0.25):
    t = np.arange(int(length * SR)) / SR
    f = midi_hz(midi)
    sig = np.sin(2*np.pi*f*t) + 0.35*np.sin(2*np.pi*2*f*t) + 0.12*np.sin(2*np.pi*3*f*t)
    env = np.clip(t / (length * 0.45), 0, 1) ** 2 * np.clip((length - t) / (length * 0.25), 0.35, 1)
    buf = np.zeros(total)
    place(buf, sig * env * level, start)
    return buf


def harm(midi, start, total, vel=0.4):
    b = np.zeros(total)
    place(b, pluck(midi, 3.5, decay=0.9993, bright=0.3, vel=vel, harmonic=True), start)
    return b


def build(T, chord_t, chord, riff, chimes, final_t, final, low, verb_s, fade=None):
    total = int(T * SR)
    gtr = np.zeros(total)
    lead = np.zeros(total)
    for i, nm in enumerate(chord):
        gtr += gswell(n(nm), chord_t + i * 0.06, total, T, rise=0.9, vel=0.6,
                      sustain=0.9999 if fade else 0.99965)
    t = np.arange(total) / SR
    first = riff[0][0]
    duck = 0.55 * np.clip((t - first + 0.2) / 0.6, 0, 1)
    if fade:
        duck *= 1 - np.clip((t - 2.8) / 1.0, 0, 1) * 0.9
    gtr *= 1 - duck
    for tt, nm, v in riff:
        lead += gswell(n(nm), tt, total, T - tt, rise=0.25, vel=v, warmth=0.5)
    for i, nm in enumerate(final):
        lead += gswell(n(nm), final_t + i * 0.05, total, T - final_t, rise=0.7, vel=0.45)
    amp = 0.7 * electric_amp(gtr, gain=1.6, clean_blend=0.5) \
        + 1.3 * electric_amp(lead, gain=1.8, clean_blend=0.45)
    st = chorus(amp, rate=0.35, depth_ms=3.0, mix=0.5)
    st = pingpong(st, 0.38, 0.57, fb=0.45, mix=0.3, tone=3000)
    ch = np.zeros(total)
    for tt, nm, v in chimes:
        ch += harm(n(nm), tt, total, v)
    st += np.stack([ch * 0.9, np.roll(ch, 360) * 0.9], 1) * 0.35
    st = shimmer_verb(st, verb_s, mix=0.5, shim=0.4)
    bed = drone(0.0, T * (1.0 if fade else 0.9), n(low), total, 0.18) \
        + whoosh(0.0, T * 0.55, total, 0.05)
    st += np.stack([bed, bed], 1)
    if fade is None:
        return finish(st, fade_out=min(1.6, T * 0.3), fade_in=0.01)
    st = finish(st, fade_out=0.05, fade_in=0.01)
    m = int(fade * SR)
    p = np.linspace(0, 1, m)
    st[-m:] *= (10 ** (-14 * p ** 2 / 20) * np.cos(p * np.pi / 2) ** 0.3)[:, None]
    return st


def v1_ps2_5s():
    return build(5.0, 0.0, ["D3", "A3", "E4", "F#4"],
                 [(1.0, "A4", 0.55), (1.55, "E5", 0.5), (2.15, "C#5", 0.6)],
                 [(2.7, "A5", 0.45), (2.95, "E6", 0.4), (3.25, "F#6", 0.35)],
                 3.0, [], "D2", 6.5, fade=2.0)


def v2_ps2_8s():
    return build(8.0, 0.2, ["D3", "A3", "E4", "F#4"],
                 [(1.6, "A4", 0.55), (2.5, "E5", 0.5), (3.4, "C#5", 0.6)],
                 [(4.2, "A5", 0.45), (4.6, "E6", 0.4), (5.0, "F#6", 0.35), (5.5, "C#6", 0.3)],
                 4.6, ["G#4", "C#5", "E5"], "D2", 6.0)


def v3_ps2_dark():
    return build(5.0, 0.0, ["D3", "A3", "E4", "F4"],
                 [(1.0, "A4", 0.55), (1.55, "E5", 0.5), (2.15, "D5", 0.6)],
                 [(2.7, "A5", 0.45), (3.0, "E6", 0.35)],
                 3.0, ["A#4", "E5"], "D2", 4.8)


if __name__ == "__main__":
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    versions = [("ps2-style-5s", v1_ps2_5s), ("ps2-style-8s-full", v2_ps2_8s),
                ("ps2-style-dark", v3_ps2_dark)]
    for name, fn in versions:
        st = fn()
        st = st / np.max(np.abs(st)) * 0.5
        wavfile.write(f"{out}/{name}-raw.wav", SR, st.astype(np.float32))
        print(name, f"{len(st)/SR:.2f}s")
