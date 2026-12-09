"""Tiny guitar + effects synth for the StarstruckOS boot sound.

Guitar strings use Karplus-Strong (a short noise burst fed through a tuned,
slightly lossy feedback loop) with a fractional-delay allpass so every note
is in tune. Everything is plain numpy/scipy, no samples are used.
"""
import numpy as np
from scipy.signal import lfilter, butter, sosfilt, fftconvolve

SR = 48000
rng = np.random.default_rng(7)


def midi_hz(m):
    return 440.0 * 2 ** ((m - 69) / 12)


NOTE = {"C": 0, "C#": 1, "D": 2, "D#": 3, "E": 4, "F": 5, "F#": 6, "G": 7,
        "G#": 8, "A": 9, "A#": 10, "B": 11}


def n(name):
    """'F#4' -> midi number."""
    pitch, octave = name[:-1], int(name[-1])
    return 12 * (octave + 1) + NOTE[pitch]


def lp(x, hz, order=2):
    return sosfilt(butter(order, hz, "low", fs=SR, output="sos"), x)


def hp(x, hz, order=2):
    return sosfilt(butter(order, hz, "high", fs=SR, output="sos"), x)


def pluck(midi, dur, decay=0.996, bright=0.6, pick=0.18, vel=1.0, harmonic=False):
    """One plucked string. decay ~ loop gain, bright 0..1, pick = pick position."""
    f = midi_hz(midi)
    period = SR / f
    total = int(dur * SR)
    N = int(np.floor(period - 0.5 - 0.1))
    d = period - 0.5 - N
    c = (1 - d) / (1 + d)
    g = decay
    L = max(N, 8)
    exc = rng.uniform(-1, 1, L)
    exc = lp(np.concatenate([exc, np.zeros(64)]), 1500 + 9000 * bright, 1)[:L]
    k = max(1, int(pick * L))
    exc = exc - np.concatenate([np.zeros(k), exc[:-k]])
    if harmonic:
        exc = lp(exc, 900, 2)
    x = np.zeros(total)
    x[:L] = exc * vel
    a = np.zeros(N + 3)
    a[0] = 1.0
    a[1] += c
    a[N] -= g / 2 * c
    a[N + 1] -= g / 2 * (1 + c)
    a[N + 2] -= g / 2
    y = lfilter([1.0, c], a, x)
    y -= y.mean()
    return y / (np.max(np.abs(y)) + 1e-9) * vel


def place(buf, sig, t, gain=1.0):
    i = int(t * SR)
    j = min(len(buf), i + len(sig))
    buf[i:j] += sig[: j - i] * gain


def guitar_amp(x, drive=1.5, mix=0.35, tone=5200):
    sat = np.tanh(drive * x) / np.tanh(drive)
    sat = sat + 0.08 * (sat ** 2 - np.mean(sat ** 2))
    y = (1 - mix) * x + mix * sat
    y = hp(y, 75)
    y = lp(y, tone, 2)
    bump = sosfilt(butter(2, [1800, 2800], "band", fs=SR, output="sos"), y)
    return y + 0.25 * bump


def chorus(x, rate=0.9, depth_ms=2.2, base_ms=9.0, mix=0.45):
    t = np.arange(len(x)) / SR
    out = []
    for phase in (0.0, np.pi):
        dly = (base_ms + depth_ms * np.sin(2 * np.pi * rate * t + phase)) * SR / 1000
        idx = np.arange(len(x)) - dly
        i0 = np.floor(idx).astype(int)
        frac = idx - i0
        i0 = np.clip(i0, 0, len(x) - 2)
        wet = x[i0] * (1 - frac) + x[i0 + 1] * frac
        out.append((1 - mix) * x + mix * wet)
    return np.stack(out, axis=1)


def pingpong(st, time_l, time_r, fb=0.38, mix=0.3, tone=3500):
    L, R = st[:, 0].copy(), st[:, 1].copy()
    dl, dr = int(time_l * SR), int(time_r * SR)
    wl, wr = np.zeros_like(L), np.zeros_like(R)
    src = lp(0.5 * (L + R), tone, 1)
    for k in range(1, 7):
        g = fb ** (k - 1)
        sig = lp(src, max(1200, tone - 350 * k), 1) * g
        if k % 2:
            off = dl + (k - 1) // 2 * (dl + dr)
            if off < len(L):
                wl[off:] += sig[: len(L) - off]
        else:
            off = (k // 2) * (dl + dr)
            if off < len(R):
                wr[off:] += sig[: len(R) - off]
    return np.stack([L + mix * wl, R + mix * wr], axis=1)


def make_ir(seconds=3.0, predelay=0.02, damp=6000, seed=3):
    r = np.random.default_rng(seed)
    n_ = int(seconds * SR)
    t = np.arange(n_) / SR
    env = np.exp(-6.9 * t / seconds)
    ir = []
    for _ in range(2):
        noise = r.standard_normal(n_) * env
        bright = lp(noise, damp, 1)
        dark = lp(noise, 1500, 1)
        mixw = np.clip(t / seconds * 1.6, 0, 1)
        x = bright * (1 - mixw) + dark * mixw
        x = np.concatenate([np.zeros(int(predelay * SR)), x])
        ir.append(x / np.sqrt(np.sum(x ** 2)))
    return np.stack(ir, axis=1)


def reverb(st, ir, mix=0.3):
    wet = np.stack([fftconvolve(st[:, 0], ir[:, 0]),
                    fftconvolve(st[:, 1], ir[:, 1])], axis=1)[: len(st)]
    wet = hp(wet.T, 180).T
    return (1 - mix) * st + mix * wet * 2.2


def finish(st, fade_out=0.8, fade_in=0.004):
    n_ = len(st)
    fi = int(fade_in * SR)
    fo = int(fade_out * SR)
    st[:fi] *= np.linspace(0, 1, fi)[:, None]
    st[-fo:] *= (0.5 + 0.5 * np.cos(np.linspace(0, np.pi, fo)))[:, None]
    return hp(st.T, 40).T


def epluck(midi, dur, sustain=0.9994, warmth=0.45, pick=0.13, pickup=0.22, vel=1.0,
           mute=False):
    y = pluck(midi, dur, decay=(0.985 if mute else sustain), bright=warmth, pick=pick, vel=1.0)
    p = int(pickup * SR / midi_hz(midi))
    if p > 0:
        y = y - 0.7 * np.concatenate([np.zeros(p), y[:-p]])
    a = int(0.004 * SR)
    y[:a] *= np.linspace(0.3, 1, a)
    return y / (np.max(np.abs(y)) + 1e-9) * vel


def compressor(x, thresh=0.25, ratio=4.0, att=0.004, rel=0.12):
    env = np.abs(x)
    a_att, a_rel = np.exp(-1 / (att * SR)), np.exp(-1 / (rel * SR))
    e = lfilter([1 - a_rel], [1, -a_rel], env)
    e = np.maximum(e, lfilter([1 - a_att], [1, -a_att], env))
    gain = np.where(e > thresh, (thresh + (e - thresh) / ratio) / (e + 1e-9), 1.0)
    return x * gain


def peq(x, f, gain_db, q=1.0):
    A = 10 ** (gain_db / 40)
    w = 2 * np.pi * f / SR
    al = np.sin(w) / (2 * q)
    b = [1 + al * A, -2 * np.cos(w), 1 - al * A]
    a = [1 + al / A, -2 * np.cos(w), 1 - al / A]
    return lfilter(b, a, x)


def electric_amp(x, gain=4.0, level=0.6, clean_blend=0.25):
    x = compressor(x / (np.max(np.abs(x)) + 1e-9), 0.3, 3.0)
    x = hp(x, 90)
    x = peq(x, 750, 4, 0.7)
    s1 = np.tanh(gain * x)
    s1 = s1 + 0.15 * s1 ** 2
    s1 = hp(s1, 60)
    s2 = np.tanh(1.6 * s1) * level
    y = clean_blend * x * level + (1 - clean_blend) * s2
    y = peq(y, 110, 3, 0.9)
    y = peq(y, 420, -3, 1.0)
    y = peq(y, 2400, 3.5, 1.2)
    return lp(y, 4800, 4)


def vibrato(x, start, rate=5.2, depth_cents=14, ramp=0.4):
    t = np.arange(len(x)) / SR
    amt = np.clip((t - start) / ramp, 0, 1)
    depth_s = (2 ** (depth_cents / 1200) - 1) / (2 * np.pi * rate)
    d = 0.002 + depth_s * amt * np.sin(2 * np.pi * rate * t)
    idx = np.arange(len(x)) - d * SR
    i0 = np.clip(np.floor(idx).astype(int), 0, len(x) - 2)
    fr = idx - np.floor(idx)
    return x[i0] * (1 - fr) + x[i0 + 1] * fr
