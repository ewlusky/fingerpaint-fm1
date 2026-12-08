#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""What the host simulator's recordings hold, a line each: the length, the peak and the level (dBFS), the offset,
the samples at full scale, and the largest step from one sample to the next (a click shows as a step near the peak
to peak range). Nothing here fails a build: it is read by eye in the log.
    wavstat.py FILE.wav ..."""
import array
import math
import sys
import wave


def db(v):
    return 20.0 * math.log10(v / 32768.0) if v > 0 else -120.0


for name in sys.argv[1:]:
    with wave.open(name, "rb") as w:
        ch, n, rate = w.getnchannels(), w.getnframes(), w.getframerate()
        a = array.array("h")
        a.frombytes(w.readframes(n))
    if sys.byteorder == "big":
        a.byteswap()
    if not n or w.getsampwidth() != 2:
        print(f"wav {name}: empty or not 16-bit")
        continue
    peak = max(abs(v) for v in a)
    rms = math.sqrt(sum(v * v for v in a) / len(a))
    full = sum(1 for v in a if abs(v) >= 32700)
    step = max((abs(a[i] - a[i - ch]) for i in range(ch, len(a))), default=0)
    mean = sum(a) / len(a)
    print(f"wav {name.split('/out/host/')[-1]}: {n / rate:.2f} s, peak {db(peak):.1f} dBFS, level {db(rms):.1f} dBFS, "
          f"offset {mean:.1f}, at full scale {full}, largest step {step} ({100.0 * step / 65535.0:.1f} % of the range)")
