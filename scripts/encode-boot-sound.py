#!/usr/bin/env python3
"""Turns the StarstruckOS startup theme into the small file the kernel plays.

Usage: encode-boot-sound.py STARTUP.wav OUT.ssbs

The theme (built by scripts/build-audio.sh from audio/source) is 48 kHz
stereo. The kernel keeps its copy small: 24 kHz stereo, 4-bit IMA ADPCM, so
five seconds take about 120 KB instead of about 960 KB. The kernel decodes it
and doubles the rate back to 48 kHz while it plays
(rust/kernel/src/audio/boot_sound.rs). Only Python's standard library is
used, and the output is the same every time for the same input.

File layout, little-endian:
  0  "SSBS"            magic
  4  u16 version (1)    6  u16 channels (2)
  8  u32 sample rate    12 u32 frames
  16 i16 left start     18 i16 right start
  20 u8 left index      21 u8 right index     22 u16 reserved (0)
  24 one byte per frame: left nibble low, right nibble high
"""
import math
import struct
import sys
import wave

STEPS = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767,
]
INDEX_CHANGE = [-1, -1, -1, -1, 2, 4, 6, 8]
TAPS = 31
CUTOFF = 0.225  # of the 48 kHz rate: 10.8 kHz, under the new 12 kHz limit


def low_pass():
    middle = (TAPS - 1) / 2
    taps = []
    for i in range(TAPS):
        x = i - middle
        sinc = 2 * CUTOFF if x == 0 else math.sin(2 * math.pi * CUTOFF * x) / (math.pi * x)
        window = 0.54 - 0.46 * math.cos(2 * math.pi * i / (TAPS - 1))
        taps.append(sinc * window)
    total = sum(taps)
    return [t / total for t in taps]


def read_wav(path):
    with wave.open(path, "rb") as wav:
        channels, width, rate = wav.getnchannels(), wav.getsampwidth(), wav.getframerate()
        if channels != 2 or rate != 48000 or width not in (2, 3):
            sys.exit(f"{path}: need 48 kHz stereo 16- or 24-bit PCM")
        raw = wav.readframes(wav.getnframes())
    samples = [[], []]
    step = width * 2
    for i in range(0, len(raw) - step + 1, step):
        for ch in range(2):
            b = raw[i + ch * width:i + (ch + 1) * width]
            value = int.from_bytes(b, "little", signed=True)
            samples[ch].append(value / (1 << (8 * width - 1)))
    return samples


def halve_rate(signal, taps):
    half = TAPS // 2
    out = []
    n = len(signal)
    for i in range(0, n, 2):
        acc = 0.0
        for k, t in enumerate(taps):
            j = i + k - half
            if 0 <= j < n:
                acc += t * signal[j]
        out.append(max(-32768, min(32767, round(acc * 32767))))
    return out


def encode(samples):
    predictor, index = samples[0], 0
    nibbles = []
    for s in samples:
        diff = s - predictor
        nibble = 0
        if diff < 0:
            nibble = 8
            diff = -diff
        step = STEPS[index]
        delta = step >> 3
        if diff >= step:
            nibble |= 4
            diff -= step
            delta += step
        step >>= 1
        if diff >= step:
            nibble |= 2
            diff -= step
            delta += step
        step >>= 1
        if diff >= step:
            nibble |= 1
            delta += step
        predictor = predictor - delta if nibble & 8 else predictor + delta
        predictor = max(-32768, min(32767, predictor))
        index = max(0, min(88, index + INDEX_CHANGE[nibble & 7]))
        nibbles.append(nibble)
    return samples[0], nibbles


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    taps = low_pass()
    left, right = (halve_rate(ch, taps) for ch in read_wav(sys.argv[1]))
    frames = len(left)
    start_l, nib_l = encode(left)
    start_r, nib_r = encode(right)
    header = b"SSBS" + struct.pack("<HHIIhhBBH", 1, 2, 24000, frames, start_l, start_r, 0, 0, 0)
    data = bytes((l & 0xF) | ((r & 0xF) << 4) for l, r in zip(nib_l, nib_r))
    with open(sys.argv[2], "wb") as out:
        out.write(header + data)


if __name__ == "__main__":
    main()
