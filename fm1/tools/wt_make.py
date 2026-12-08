#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""FINGERPAINT FM-1: the wavetables, worked out here and written to fm1/app/fpm_wt.h.

    python3 fm1/tools/wt_make.py [--check] [--wav preview.wav]

Six tables of eight waves each. A sound sweeps through its table with the finger (PRESS, SLIDE) and at the start of a
note. Every wave is one cycle of 256 samples in 8 bits, kept four times over with at most 64, 32, 16 and 8 harmonics:
the engine reads the version whose top harmonic stays under half the sample rate at the note's pitch, so no wave
aliases. Every wave is made here from its harmonics (nothing is sampled), all waves keep each harmonic's phase, so two
neighbours blend without holes, and the eight waves of a table are equally loud.

--check: the header in the repository is what this script writes (the build's test runs it).
"""
import os
import sys
import wave

import numpy as np

L, H, FRAMES = 256, 64, 8
MIPS = (64, 32, 16, 8)
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', 'app', 'fpm_wt.h')
n = np.arange(1, H + 1, dtype=np.float64)


def from_cycle(y):
    """one drawn cycle (any length) -> its first H harmonics, as complex numbers (a sine is -0.5j)"""
    S = np.fft.rfft(np.asarray(y, dtype=np.float64)) / len(y)
    S = S[1:H + 1]
    return np.concatenate([S, np.zeros(H - len(S), complex)])


def sines(amp):
    """harmonic amplitudes -> harmonics, all in sine phase (a sawtooth's). Every wave of every table has these phases,
    so two neighbours never cancel when they are blended."""
    return -0.5j * np.asarray(amp, dtype=np.float64)


def drawn(y):
    """a drawn cycle -> harmonics as loud as its own, in sine phase (it sounds the same; its picture changes)"""
    return sines(2.0 * np.abs(from_cycle(y)))


def bump(centre, width):
    return np.exp(-0.5 * ((n - centre) / width) ** 2)


def formants(f0, fs, bw, tilt=1.0):
    """a buzz (1/n^tilt) through resonances at fs (Hz), for a voice whose pitch is f0"""
    a = n ** -tilt
    g = np.zeros(H)
    for f, b, lvl in zip(fs, bw, (1.0, 0.7, 0.35)):
        g += lvl / np.sqrt(1.0 + ((n * f0 - f) / b) ** 2)
    return a * g


def lerp_rows(rows, k):
    """row k of FRAMES, between the given anchors (spread evenly)"""
    x = k * (len(rows) - 1) / (FRAMES - 1.0)
    i = min(int(x), len(rows) - 2)
    t = x - i
    return (1 - t) * np.asarray(rows[i], float) + t * np.asarray(rows[i + 1], float)


def t_vowels():
    """OO, OH, AH, EH, EE: a voice that opens"""
    V = [(350, 600, 2700), (400, 800, 2600), (650, 1080, 2650), (400, 1700, 2600), (290, 1870, 2800)]
    return [sines(formants(110.0, lerp_rows(V, k), (70, 100, 160), 1.0)) for k in range(FRAMES)]


def t_sync():
    """a sawtooth forced to start again by a slower one: the classic tearing lead, from 1 to 4.5 times"""
    out = []
    N = 4096
    t = np.arange(N) / N
    for k in range(FRAMES):
        r = 1.0 + 3.5 * k / (FRAMES - 1.0)
        y = (2.0 * ((t * r) % 1.0) - 1.0) * (0.5 - 0.5 * np.cos(2 * np.pi * t))   # (it fades at the cycle's ends)
        a = 2.0 * np.abs(from_cycle(y))
        saw = 1.0 / n
        out.append(sines(saw if k == 0 else a / a.max() + 0.3 * saw))                 # (the note itself stays under it)
    return out


def t_chip():
    """a game console's voices: its triangle in steps, three widths of pulse, sawtooths of 2, 3 and 4 bits, a sine of 3"""
    N = 4096
    t = np.arange(N) / N
    tri = 1.0 - 4.0 * np.abs(t - 0.5)

    def q(y, bits):
        lv = 2 ** bits
        return np.floor((y * 0.5 + 0.5) * lv * 0.9999) / (lv - 1) * 2.0 - 1.0

    waves = [q(tri, 4), np.where(t < 0.5, 1.0, -1.0), np.where(t < 0.25, 1.0, -1.0), np.where(t < 0.125, 1.0, -1.0),
             q(2 * t - 1, 2), q(2 * t - 1, 3), q(2 * t - 1, 4), q(np.sin(2 * np.pi * t), 3)]
    return [drawn(w - np.mean(w)) for w in waves]


def t_glass():
    """a rubbed glass: the note itself and one group of overtones that climbs from the 2nd to the 22nd"""
    out = []
    for k in range(FRAMES):
        c = 2.0 * (11.0 ** (k / (FRAMES - 1.0)))
        a = 1.0 * (n == 1) + 0.9 * bump(c, 0.9 + 0.12 * c) + 0.25 / n ** 2
        out.append(sines(a))
    return out


def t_growl():
    """a bass that says YOI: a sawtooth with two resonances that move apart, the odd harmonics a little louder"""
    F = [(220, 700, 2000), (300, 900, 2200), (420, 1100, 2400), (560, 1300, 2500), (700, 1600, 2600), (820, 2000, 2700),
         (700, 2400, 2900), (500, 2800, 3100)]
    out = []
    for k in range(FRAMES):
        a = formants(55.0, F[k], (60, 110, 200), 0.85) * np.where(n % 2 == 1, 1.0, 0.75)
        a[0] = max(a[0], 0.8 * a.max())                                # (a bass keeps its bottom whatever it says)
        out.append(sines(a))
    return out


def t_bars():
    """an organ's drawbars pulled out one after the other: 8', 4', 2 2/3', 2', 1 3/5', 1 1/3', 1', then all of them hard"""
    order = [1, 2, 3, 4, 5, 6, 8]
    out = []
    for k in range(FRAMES):
        a = np.zeros(H)
        for j, h in enumerate(order):
            if j <= k:
                a[h - 1] = 1.0 if j == 0 else 0.8 - 0.05 * j
        if k == FRAMES - 1:
            a[[9, 11, 15]] = 0.35                                      # (the last one: the top of the organ as well)
        out.append(sines(a))
    return out


TABLES = [("VOWELS", t_vowels), ("SYNC", t_sync), ("CHIP", t_chip), ("GLASS", t_glass), ("GROWL", t_growl),
          ("BARS", t_bars)]


def render(S, hmax):
    """harmonics -> one cycle of L samples holding harmonics 1..hmax"""
    T = np.zeros(L // 2 + 1, complex)
    k = min(hmax, H)
    T[1:k + 1] = S[:k]
    return np.fft.irfft(T, L) * L


def build():
    bank = np.zeros((len(TABLES), FRAMES, len(MIPS), L), np.int8)
    for ti, (_, fn) in enumerate(TABLES):
        waves = fn()
        full = [render(S, H) for S in waves]
        # one loudness for all eight waves of a table: the loudest that the peakiest of them can have in 8 bits
        level = min([0.36] + [np.sqrt(np.mean(y ** 2)) / np.abs(y).max() for y in full])
        for fi, S in enumerate(waves):
            g = level / np.sqrt(np.mean(full[fi] ** 2))
            for mi, h in enumerate(MIPS):
                bank[ti, fi, mi] = np.clip(np.round(render(S, h) * g * 127.0), -127, 127)
    return bank


def header(bank):
    o = []
    o.append("/* FINGERPAINT for the FM-1 - the wavetables. Written by fm1/tools/wt_make.py: change that, not this.\n"
             " * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).\n"
             " *\n"
             " * %d tables of %d waves; a wave is one cycle of %d samples, kept %d times with at most %s harmonics.\n"
             " * FPW[table][wave][version]: read the version whose harmonics, times the note's pitch, stay under half\n"
             " * the sample rate. */\n" % (len(TABLES), FRAMES, L, len(MIPS), ", ".join(map(str, MIPS))))
    o.append("#pragma once\n#include <stdint.h>\n")
    o.append("#define FPW_LEN %d\n#define FPW_TABLES %d\n#define FPW_FRAMES %d\n#define FPW_MIPS %d\n" % (L, len(TABLES), FRAMES, len(MIPS)))
    o.append("enum { %s };\n" % ", ".join("FPW_" + nm for nm, _ in TABLES))
    o.append("static const uint8_t FPW_HARM[FPW_MIPS] = {%s};\n" % ", ".join(map(str, MIPS)))
    o.append("static const int8_t FPW[FPW_TABLES][FPW_FRAMES][FPW_MIPS][FPW_LEN] = {\n")
    for ti, (nm, _) in enumerate(TABLES):
        o.append(" { /* %s */\n" % nm)
        for fi in range(FRAMES):
            o.append("  {\n")
            for mi in range(len(MIPS)):
                v = bank[ti, fi, mi].tolist()
                rows = [",".join(map(str, v[i:i + 32])) for i in range(0, L, 32)]
                o.append("   {" + ",\n    ".join(rows) + "},\n")
            o.append("  },\n")
        o.append(" },\n")
    o.append("};\n")
    return "".join(o)


def preview(bank, path, sr=44100):
    """every table swept from its first wave to its last, 2.5 s each at 110 Hz"""
    out = []
    for ti in range(len(TABLES)):
        N = int(sr * 2.5)
        ph = (np.arange(N) * 110.0 / sr) % 1.0
        pos = np.linspace(0, FRAMES - 1, N)
        i0 = np.minimum(np.floor(pos).astype(int), FRAMES - 2)
        w = pos - i0
        T = bank[ti, :, 0].astype(np.float64) / 127.0
        x = ph * L
        xi = np.floor(x).astype(int) % L
        xf = x - np.floor(x)
        a = T[i0, xi] * (1 - xf) + T[i0, (xi + 1) % L] * xf
        b = T[i0 + 1, xi] * (1 - xf) + T[i0 + 1, (xi + 1) % L] * xf
        env = np.minimum(1, np.minimum(np.arange(N), N - np.arange(N)) / (0.01 * sr))
        out += [(a * (1 - w) + b * w) * env * 0.7, np.zeros(int(sr * 0.2))]
    y = np.concatenate(out)
    with wave.open(path, 'wb') as f:
        f.setnchannels(1)
        f.setsampwidth(2)
        f.setframerate(sr)
        f.writeframes(np.round(y * 32000).astype('<i2').tobytes())


def main():
    bank = build()
    text = header(bank)
    if '--wav' in sys.argv:
        preview(bank, sys.argv[sys.argv.index('--wav') + 1])
    if '--check' in sys.argv:
        if open(OUT).read() != text:
            sys.exit("fm1/app/fpm_wt.h is not what fm1/tools/wt_make.py writes: run the script")
        print("wt_make: fpm_wt.h is up to date (%d bytes of waves)" % bank.size)
        return
    with open(OUT, 'w') as f:
        f.write(text)
    print("wt_make: %s, %d bytes of waves" % (os.path.normpath(OUT), bank.size))


if __name__ == '__main__':
    main()
