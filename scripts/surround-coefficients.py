#!/usr/bin/env python3
"""Print the virtual-surround filter table used by rust/kernel/src/audio/surround.rs.

StarstruckOS virtual surround uses the spherical-head model from C. P. Brown
and R. O. Duda, "A Structural Model for Binaural Sound Synthesis", IEEE
Transactions on Speech and Audio Processing 6(5), 1998: for each virtual
speaker and each ear, a delay (interaural time difference) and a one-pole,
one-zero head-shadow filter. No measured head data is used.

The filter is H(s) = (alpha*s + beta) / (s + beta), beta = 2c/a, turned into
a digital filter with the bilinear transform at 48 kHz:
    y[n] = b0*x[n] + b1*x[n-1] - a1*y[n-1]
Coefficients are printed in Q14. Run it and paste the output into
surround.rs when the model or speaker angles change.
"""
import math

SAMPLE_RATE = 48_000
HEAD_RADIUS_M = 0.0875
SPEED_OF_SOUND_M_S = 343.0
ALPHA_MIN = 0.1
THETA_MIN = math.radians(150.0)
Q = 14

# 7.1 channel order used by HD Audio and Windows: FL FR FC LFE BL BR SL SR.
# Azimuth in degrees, negative to the left. The bass channel has no place.
SPEAKERS = [("FL", -30), ("FR", 30), ("FC", 0), ("LFE", None),
            ("BL", -135), ("BR", 135), ("SL", -90), ("SR", 90)]
EARS = (-90, 90)


def alpha(theta):
    return (1 + ALPHA_MIN / 2) + (1 - ALPHA_MIN / 2) * math.cos(theta / THETA_MIN * math.pi)


def delay_seconds(theta):
    a_over_c = HEAD_RADIUS_M / SPEED_OF_SOUND_M_S
    if theta < math.pi / 2:
        return -a_over_c * math.cos(theta)
    return a_over_c * (theta - math.pi / 2)


def main():
    beta = 2 * SPEED_OF_SOUND_M_S / HEAD_RADIUS_M
    k = 2 * SAMPLE_RATE
    rows = []
    for name, azimuth in SPEAKERS:
        if azimuth is None:
            rows.append((name, None))
            continue
        ears = []
        for ear in EARS:
            difference = abs(azimuth - ear) % 360
            theta = math.radians(min(difference, 360 - difference))
            a = alpha(theta)
            b0 = (a * k + beta) / (k + beta)
            b1 = (beta - a * k) / (k + beta)
            a1 = (beta - k) / (k + beta)
            ears.append((b0, b1, a1, delay_seconds(theta)))
        rows.append((name, ears))
    earliest = min(e[3] for _, ears in rows if ears for e in ears)
    print("const EAR_FILTERS: [[EarFilter; 2]; CHANNELS_7_1] = [")
    for name, ears in rows:
        if ears is None:
            print(f"    // {name}: no position; fed straight to both ears.")
            print("    [EarFilter::PASS, EarFilter::PASS],")
            continue
        parts = []
        for b0, b1, a1, d in ears:
            parts.append(
                f"EarFilter {{ b0: {round(b0 * 2**Q)}, b1: {round(b1 * 2**Q)}, "
                f"a1: {round(a1 * 2**Q)}, delay: {round((d - earliest) * SAMPLE_RATE)} }}")
        print(f"    // {name}")
        print(f"    [\n        {parts[0]},\n        {parts[1]},\n    ],")
    print("];")


if __name__ == "__main__":
    main()
