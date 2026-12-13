#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""FINGERPAINT, FM-1 edition: the engine and the player on the bench. No FM-1, no toolchain, no fm1-base: a C compiler
and Python 3 with numpy. It builds fm1/test/fphost.c, plays scripts through it and listens to what came out.

    python3 fm1/test/check.py            every check, a line each; the exit code says whether all passed
    python3 fm1/test/check.py v09 field  only the checks whose name holds one of these words
    python3 fm1/test/check.py --ref      write ref13.json, the levels the v09 check holds the build to, from this build
    python3 fm1/test/check.py --v09 OLD  write v09.json from OLD, a fphost built from version 0.9's engine (before 1.3)

What it holds the build to:
  v09      everything version 0.9 could do (its twenty sounds under a key and a finger, loops, layers, the effects,
           undo, redo, stop, play) sounds as 1.3 plays it, window by window against fm1/test/ref13.json
  lightpad touches shaped as a linked ROLI Lightpad sends them: the lightest touch is heard, leaning in swells, slide
           brightens, glide is a semitone a pad, a slow lift rings, single-channel mode still expresses, the grids are the
           pad's, the side button steps the parts, SUSTAIN holds
  pad      fpm_pad.c's settings messages byte for byte, the link's handshake, the side button (fm1/test/padtest.c)
  grid     FINGERPAINT GRID (our Lightpad program) loaded into a pretend pad byte for byte, over USB- and Bluetooth-sized
           packets and with packets lost; it answers; screens go into its heap; the side button (fm1/test/gridtest.c)
  fx       each of the sixteen effects clearly heard over a loop and live at the default DEPTH; pressing goes deeper
  sounds   the ten new sounds are in tune, as loud as the old ones, end when let go, and answer to PRESS and SLIDE the
           way the manual says
  density  DENSITY thins a loop from the soft notes up, the same notes every round, each lower setting out of the one
           above, and all of them back at 100; a layer recorded under a DENSITY plays in full there
  drift    DRIFT 0 repeats; above it rounds differ, a change is held, the same dice give the same music, 0 is as before
  ear      a line painted note after note: the field steps as the player stepped, and not just back
  field    paint plays on the beat and from the painted notes only, repeats, thins to the note, turns with the dice
           number, fades in STAY's time, follows a loop's clock, stops and starts with the loops, is written into a
           layer as it was heard, makes a first loop whole bars, and FX + REC takes the field first and the loop second
"""
import json
import os
import re
import subprocess
import sys
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.join(HERE, "..", "app")
OUT = os.path.join(HERE, "..", "out", "check")
SR = 44100
HOST = os.path.join(OUT, "fphost")
fails = []
ran = 0


def ok(cond, name, detail=""):
    global ran
    ran += 1
    if cond:
        print("ok    %s" % name)
    else:
        print("FAIL  %s  %s" % (name, detail))
        fails.append(name)


def build():
    os.makedirs(OUT, exist_ok=True)
    cc = os.environ.get("CC", "cc")
    cmd = [cc, "-O2", "-Wall", "-Wextra", "-Wno-misleading-indentation", "-Wno-unused-parameter", "-DFP_TEST_TRACE",
           "-o", HOST, os.path.join(HERE, "fphost.c"), os.path.join(APP, "fpm_engine.c"), os.path.join(APP, "fpm_play.c")]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit("check.py: the bench did not build:\n" + r.stdout + r.stderr)
    if r.stderr.strip():
        print(r.stderr)
    return r.stderr.strip() == ""


def sound_names():
    src = open(os.path.join(APP, "fpm_engine.c")).read()
    return re.findall(r'^  \{ "([A-Z0-9 ]+)",\s+K_', src, re.M)


NAMES = sound_names()
V09 = ["GLASS KEYS", "NYLON", "MALLETS", "SQUEEZEBOX", "SUB PRESS", "ACID SLIDE", "FM BASS", "RUBBER BASS", "SAW HERO",
       "PULSE HERO", "BREATH", "BOWED", "SWELL PAD", "TAPE STRINGS", "CHOIR GLASS", "SHIMMER", "DRONE", "KIT 808",
       "KIT TIGHT", "KIT GLITCH"]
NEW = ["DRAWBARS", "CHIP KEYS", "GLASS HARP", "GROWL BASS", "SYNC HERO", "SWARM", "CHAOS", "VOWELS", "HIVE", "EMBERS"]


def ix(name, names=None):
    return (names or NAMES).index(name)


def run(script, name="x", host=None):
    """-> (the sound as floats, frames x 2; the trace's lines)"""
    if isinstance(script, (list, tuple)):
        script = "\n".join(script)
    p = os.path.join(OUT, name)
    open(p + ".txt", "w").write(script + "\n")
    subprocess.run([host or HOST, p + ".txt", "-o", p + ".wav", "-t", p + ".trace", "-q"], check=True)
    with wave.open(p + ".wav") as w:
        a = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2).astype(np.float64) / 32768
    return a, open(p + ".trace").read().splitlines()


def notes(tr, kind, part=None):
    """the notes of one kind that started (L a loop's, F a field's, T a touch's): (frame, note, strike)"""
    o = []
    for l in tr:
        f = l.split()
        if f[0] == "on" and f[5] == kind and (part is None or int(f[2]) == part):
            o.append((int(f[1]), int(f[3]), float(f[4])))
    return o


def marks(tr):
    return {l.split()[2]: int(l.split()[1]) for l in tr if l.startswith("mark ")}


def lines(tr, what):
    return [l.split() for l in tr if l.startswith(what + " ")]


def rms(x):
    return float(np.sqrt(np.mean(x ** 2))) if len(x) else 0.0


def db(v):
    return 20 * np.log10(max(v, 1e-9))


def pitch(x, lo=40, hi=1200):
    x = x - x.mean()
    n = len(x)
    f = np.fft.rfft(x * np.hanning(n), 4 * n)
    ac = np.fft.irfft(np.abs(f) ** 2)[:n]
    a, b = int(SR / hi), int(SR / lo)
    i = a + int(np.argmax(ac[a:b]))
    best = ac[i]
    for j in range(a + 1, i):                # the first peak nearly as high as the best (or it reads an octave low)
        if ac[j] > 0.92 * best and ac[j] >= ac[j - 1] and ac[j] >= ac[j + 1]:
            i = j
            break
    y0, y1, y2 = ac[i - 1], ac[i], ac[i + 1]
    d = 0.5 * (y0 - y2) / (y0 - 2 * y1 + y2) if (y0 - 2 * y1 + y2) != 0 else 0
    return SR / (i + d)


def centroid(x):
    s = np.abs(np.fft.rfft(x * np.hanning(len(x))))
    f = np.fft.rfftfreq(len(x), 1 / SR)
    return float((s * f).sum() / max(s.sum(), 1e-12))


def wobble(x, w=882):
    env = np.array([rms(x[i:i + w]) for i in range(0, len(x) - w, w)])
    return float(env.std() / max(env.mean(), 1e-9))


def finger(note, strike=100, press=None, slide=None, ch=1):
    o = []
    if slide is not None:
        o.append("midi %d 74 %d" % (0xB0 + ch, slide))
    o.append("midi %d %d %d" % (0x90 + ch, note, strike))
    if press is not None:
        o.append("midi %d %d 0" % (0xD0 + ch, press))
    return o


def lift(note, ch=1):
    return ["midi %d %d 64" % (0x80 + ch, note)]


# ---------------------------------------------------------------------------------------------- version 0.9 ----
def v09_script(names):
    i = lambda n: ix(n, names)
    o = ["set sound0 %d" % i("GLASS KEYS"), "set sound1 %d" % i("SUB PRESS"), "set sound2 %d" % i("SAW HERO"),
         "set sound3 %d" % i("KIT 808")]
    for n in V09:                             # every sound: a key that leans in, then a finger that glides and slides
        o += ["set sound0 %d" % i(n), "wait 20", "key 7 100", "wait 150", "kpress 7 60", "wait 150", "kpress 7 127",
              "wait 200", "key 7 0", "wait 500", "midi 0xB1 74 64", "midi 0x91 55 90", "wait 60", "midi 0xD1 80 0",
              "wait 60", "midi 0xE1 0 72", "wait 80", "midi 0xB1 74 100", "wait 80", "midi 0xD1 127 0", "wait 100",
              "midi 0x81 55 40", "wait 500"]
    # loops: part 3 from the keys, a layer on it, part 4's drums from the pad, four effects, a layer off and back,
    # stop and play
    o += ["set sound0 %d" % i("GLASS KEYS"), "tap PART3", "wait 30", "tap REC", "wait 30", "key 7 90", "wait 200",
          "key 7 0", "wait 100", "key 11 110", "wait 250", "key 11 0", "wait 150", "key 14 70", "wait 200", "key 14 0",
          "wait 100", "tap REC", "wait 1200",
          "tap REC", "wait 100", "key 19 100", "wait 300", "kpress 19 100", "wait 200", "key 19 0", "wait 400",
          "tap REC", "wait 1100",
          "tap PART4", "wait 20", "tap REC", "wait 10", "midi 0x92 36 120", "wait 100", "midi 0x82 36 0", "wait 420",
          "midi 0x92 38 100", "wait 100", "midi 0x82 38 0", "wait 420", "tap REC", "wait 2500",
          "btn FX 1", "wait 20", "key 2 100", "wait 600", "key 2 0", "wait 100", "key 9 100", "wait 500", "key 9 0",
          "wait 100", "key 16 100", "wait 500", "key 16 0", "wait 50", "key 24 100", "wait 600", "key 24 0", "btn FX 0",
          "wait 1500",
          "btn REC 1", "wait 1200", "btn REC 0", "wait 800", "tap REDO", "wait 1000", "tap PLAY", "wait 600",
          "tap PLAY", "wait 2000"]
    return o


def prints(a, w=4096):
    """a recording as a list: the level of every window of each side, in tenths of a dB (-900 = silence)"""
    n = len(a) // w
    e = (a[:n * w] ** 2).reshape(n, w, 2).mean(axis=1)
    return np.maximum(-900, np.round(100 * np.log10(np.maximum(e, 1e-12)))).astype(int)


REF = os.path.join(HERE, "ref13.json")


def check_v09():
    """version 0.9's script (its twenty sounds under a key and a finger, loops, layers, effects, undo, redo, stop, play)
    against the levels 1.3 played it at. Until 1.3 it was held to 0.9's own engine (v09.json, in the history); 1.3 changed
    every level on purpose (the strike curve, the press bloom, the settling, PUMP and ECHO), so 1.3 is the reference now:
    a change that moves a window by more than 0.2 dB is a change to say, and then write the reference again (--ref)."""
    ref = json.load(open(REF))
    a, _ = run(v09_script(NAMES), "v09")
    got = prints(a)
    want = np.array(ref["levels"]).reshape(-1, 2)
    ok(len(a) == ref["frames"] and got.shape == want.shape, "v09: as long as it was", "%d frames, was %d" % (len(a), ref["frames"]))
    if got.shape == want.shape:
        loud = np.maximum(got, want) > -700
        diff = np.abs(got - want)
        worst = int(diff[loud].max()) if loud.any() else 0
        ok(worst <= 2, "v09: 0.9's sounds, loops and effects as 1.3 plays them", "a window is %.1f dB off" % (worst / 10))


def write_ref():
    a, _ = run(v09_script(NAMES), "v09ref")
    json.dump({"what": "FINGERPAINT FM-1 1.3 playing check.py's v09 script: the level of every 4096 frames of each side, "
                       "in tenths of a dB", "frames": len(a), "levels": prints(a).reshape(-1).tolist()},
              open(REF, "w"), separators=(",", ":"))
    print("ref13.json: %d frames" % len(a))


def write_v09(old_host):
    names = V09                                # (version 0.9 numbered its sounds in this order)
    order = ["GLASS KEYS", "NYLON", "MALLETS", "SQUEEZEBOX", "SUB PRESS", "ACID SLIDE", "FM BASS", "RUBBER BASS",
             "SAW HERO", "PULSE HERO", "BREATH", "BOWED", "SWELL PAD", "TAPE STRINGS", "CHOIR GLASS", "SHIMMER", "DRONE",
             "KIT 808", "KIT TIGHT", "KIT GLITCH"]
    os.makedirs(OUT, exist_ok=True)
    a, _ = run(v09_script(order), "v09old", host=old_host)
    json.dump({"what": "version 0.9's engine playing check.py's v09 script: the level of every 4096 frames of each "
                       "side, in tenths of a dB", "frames": len(a), "levels": prints(a).reshape(-1).tolist()},
              open(os.path.join(HERE, "v09.json"), "w"), separators=(",", ":"))
    print("v09.json: %d frames" % len(a))
    return names


# ------------------------------------------------------------------------------------------------ the sounds ----
def one(name, press, slide=0.0, note=60, hold=2.0):
    s = ["set sound0 %d" % ix(name), "set slide_abs 1", "wait 50"] + finger(note, 100, int(press * 127), int(64 + slide * 63)) \
        + ["wait %d" % int(hold * 1000)] + lift(note) + ["wait 2500"]
    a, _ = run(s, "snd")
    m = a.mean(axis=1)
    return m, m[int(0.8 * SR):int((hold - 0.1) * SR)], a


def check_sounds():
    ok(len(NAMES) == 30 and all(n in NAMES for n in V09 + NEW), "sounds: thirty, the twenty of 0.9 among them", str(len(NAMES)))
    old = []
    for n in V09[:17]:
        _, seg, _ = one(n, 0.72)
        old.append(db(rms(seg)))
    mid = float(np.median([v for v in old if v > -30]))  # (the held ones: NYLON and RUBBER BASS have died away by then)
    for n in NEW:
        m, seg, a = one(n, 0.72)
        lvl, p = db(rms(seg)), pitch(seg)
        cents = (1200 * np.log2(p / 261.63)) % 1200         # (a bass, or a sound with an octave below, reads octaves down)
        cents = min(cents, 1200 - cents)
        struck = n == "GLASS HARP"
        ok(cents < 25, "sounds: %s is in tune" % n, "%.0f cents" % cents)
        ok(mid - 4 <= lvl <= mid + 4 or (struck and mid - 8 <= lvl <= mid + 4), "sounds: %s is as loud as the others" % n,
           "%.1f dB (the old ones: %.1f to %.1f)" % (lvl, min(old), max(old)))
        ok(np.abs(a).max() < 0.95 and np.isfinite(a).all(), "sounds: %s stays under full level" % n, "%.2f" % np.abs(a).max())
        ok(db(rms(m[-int(0.3 * SR):])) < -34, "sounds: %s ends when it is let go" % n, "%.1f dB two seconds later" % db(rms(m[-int(0.3 * SR):])))
    # SWARM: PRESS pulls the five into one voice, SLIDE up frees them, down locks them
    w = {}
    for key, pr, sl in (("soft", 0.3, 0), ("mid", 0.72, 0), ("hard", 1.0, 0), ("down", 0.72, -1), ("up", 0.72, 1)):
        _, seg, _ = one("SWARM", pr, sl)
        w[key] = (wobble(seg), db(rms(seg)))
    ok(w["hard"][0] < 0.7 * w["soft"][0] and w["hard"][1] > w["soft"][1] + 1.5, "sounds: SWARM comes together under PRESS", str(w))
    ok(w["down"][0] < 0.7 * w["up"][0], "sounds: SWARM spreads with SLIDE", str(w))
    for n in ("CHAOS", "EMBERS"):
        _, s0, _ = one(n, 0.05)
        _, s1, _ = one(n, 1.0)
        ok(centroid(s1) > 1.25 * centroid(s0), "sounds: %s gets rougher under PRESS" % n, "%.0f Hz, %.0f Hz" % (centroid(s0), centroid(s1)))
    for n in ("VOWELS", "SYNC HERO", "GROWL BASS", "DRAWBARS", "CHIP KEYS"):
        cs = []
        for pr, sl in ((0.05, 0), (1.0, 0), (0.5, -1), (0.5, 1)):
            _, seg, _ = one(n, pr, sl)
            cs.append(centroid(seg))
        moved = max(max(cs[0], cs[1]) / min(cs[0], cs[1]), max(cs[2], cs[3]) / min(cs[2], cs[3]))
        ok(moved > 1.15, "sounds: %s moves through its table under the finger" % n, " ".join("%.0f" % c for c in cs))
    r = subprocess.run([sys.executable, os.path.join(HERE, "..", "tools", "wt_make.py"), "--check"], capture_output=True, text=True)
    ok(r.returncode == 0, "sounds: fpm_wt.h is what tools/wt_make.py writes", (r.stdout + r.stderr).strip()[-200:])


# ------------------------------------------------------------------------------------- DENSITY and DRIFT ----
STRIKES = [127, 40, 90, 60, 110, 30, 80, 50, 120, 45, 95, 65, 105, 35, 85, 55]


def loop16(extra, before=()):
    o = ["set sound0 %d" % ix("GLASS KEYS")] + list(before) + ["tap PART1", "wait 30", "tap REC", "wait 5"]
    for i, v in enumerate(STRIKES):
        o += ["key %d %d" % (2 + (i * 5) % 20, v), "wait 60", "key %d 0" % (2 + (i * 5) % 20), "wait 65"]
    return o + ["tap REC", "mark closed"] + list(extra)


def rounds(sets, name, before=()):
    """the loop of sixteen notes, with a setting changed just before some rounds -> {round: {(place, note): strike}}"""
    a, tr = run(loop16(["wait 9000", "print st"], before), name + "0")
    L = int(lines(tr, "st")[-1][5])
    ex, t = [], 0.0
    for r, cmd in sets:
        at = r * L / 44.1 - 20
        ex += ["wait %.2f" % (at - t), cmd]
        t = at
    ex += ["wait %.2f" % ((max(r for r, _ in sets) + 3) * L / 44.1 - t)]
    a, tr = run(loop16(ex, before), name)
    t0 = marks(tr)["closed"]
    R = {}
    for f, n, v in notes(tr, "L"):
        if f >= t0:
            R.setdefault((f - t0) // L, {})[((f - t0) % L, n)] = round(v, 3)
    return R, a


def check_density():
    R, _ = rounds([(2, "set density0 0.5"), (5, "set density0 0.25"), (8, "set density0 0.75"), (10, "set density0 1"), (12, "set density0 0")], "dens")
    full, half, quarter, three = R[0], R[3], R[6], R[9]
    ok(len(full) == 16 and R[1] == full, "density: at 100 every note, every round")
    ok(6 <= len(half) <= 10 and 2 <= len(quarter) <= 6 and 11 <= len(three) <= 15, "density: 50, 25 and 75 leave about that share", "%d %d %d of 16" % (len(half), len(quarter), len(three)))
    ok(set(quarter) <= set(half) <= set(three) <= set(full), "density: each lower setting is out of the one above")
    ok(R[3] == R[4] and R[6] == R[7], "density: the same notes every round")
    gone = [v for k, v in full.items() if k not in half]
    ok(np.mean(list(half.values())) > np.mean(gone) + 0.1 and max(full.values()) in quarter.values(), "density: the soft notes go first", "%.2f stay, %.2f go" % (np.mean(list(half.values())), np.mean(gone)))
    ok(R[10] == full and R[11] == full, "density: back at 100 all of them are back, as they were")
    ok(12 not in R and 13 not in R, "density: at 0 the loop is silent")
    R, _ = rounds([(2, "set density0 0.25"), (4, "set density0 1")], "dens2", before=["set density0 0.5"])
    ok(len(R[0]) == 16 and len(R[1]) == 16, "density: a layer recorded at 50 plays in full at 50", "%d" % len(R[0]))
    ok(4 <= len(R[3]) <= 12 and R[4] == R[0], "density: and thins below it, and is whole again above", "%d" % len(R[3]))


def check_drift():
    for dr, hold in ((0.2, 4), (0.5, 2), (1.0, 1)):
        sets = [(2, "set density0 0.5"), (4, "set drift0 %g" % dr), (16, "set drift0 0")]
        R, a = rounds(sets, "drift")
        R2, a2 = rounds(sets, "drift2")
        ok(R == R2 and np.array_equal(a, a2), "drift %g: the same dice, the same music" % dr)
        base = R[3]
        seq = [R.get(i, {}) for i in range(4, 16)]
        changes = sum(1 for i in range(1, len(seq)) if seq[i] != seq[i - 1])
        ok(any(s != base for s in seq), "drift %g: rounds differ from the loop at rest" % dr)
        ok(changes <= len(seq) // hold + 1 and (hold == 1 or any(seq[i] == seq[i - 1] for i in range(1, len(seq)))), "drift %g: a change is heard %d times before the next" % (dr, hold), "%d changes in %d rounds" % (changes, len(seq)))
        ok(all(k in R[0] for s in seq for k in s), "drift %g: only notes that were played" % dr)
        ok(R[17] == base and R[18] == base, "drift %g: at 0 it is the loop again" % dr)
        worst = max(abs(v / R[0][k] - 1) for s in seq for k, v in s.items())
        ok(worst <= 0.6 * dr + 0.02, "drift %g: a strike moves by no more than DRIFT allows" % dr, "%.2f" % worst)
    R, _ = rounds([(2, "set drift0 1"), (8, "set drift0 0")], "drift3")
    ok(all(len(R[i]) == 16 for i in range(2, 8)) and R[3] != R[0] and R[9] == R[0], "drift: at DENSITY 100 no note is lost, and 0 is the loop again")


# -------------------------------------------------------------------------------------------------- FIELD ----
PAINT = ["key 2 110", "key 7 80", "key 11 50", "wait 300", "key 2 0", "key 7 0", "key 11 0"]
PAINTED = {55, 60, 64}
BEAT = SR * 60 / 120


def field_pre(more=()):
    return ["set sound0 %d" % ix("GLASS KEYS"), "set mode 4", "set stay0 5"] + list(more) + ["tap PART1", "wait 30"]


def fx_tap(b):
    return ["btn FX 1", "wait 20", "tap %s" % b, "wait 20", "btn FX 0"]


def by_step(f, step, t0=0):
    return {int(round((fr - t0) / step)): (n, round(v, 2)) for fr, n, v in f}


def check_field():
    step = BEAT / 2
    # by itself: on the tempo's eighths, from the painted notes, the same two bars again and again
    a, tr = run(field_pre() + PAINT + ["mark painted", "wait 16s", "print field 0"], "f1")
    f = notes(tr, "F")
    ok(len(f) >= 60 and {n for _, n, _ in f} == PAINTED, "field: plays on, the painted notes and no others", "%d notes: %s" % (len(f), sorted({n for _, n, _ in f})))
    ok(sorted(n for _, n, _ in notes(tr, "T")) == sorted(PAINTED), "field: the keys that paint are heard as they are played")
    off = max(abs((x[0] - f[0][0]) / step - round((x[0] - f[0][0]) / step)) * step for x in f)
    ok(off <= 33, "field: every note on its step", "%.0f frames off" % off)
    s = by_step(f, step)
    P = {}
    for k, v in s.items():
        P.setdefault(k // 16, {})[k % 16] = v
    whole = [P[i] for i in sorted(P) if len(P[i]) == 16]
    ok(len(whole) >= 3 and all(p == whole[1] for p in whole[1:]), "field: at DRIFT 0 the phrase of two bars repeats")
    hist = [sum(1 for _, n, _ in f if n == k) for k in (55, 60, 64)]
    fl = lines(tr, "field")[-1]
    ok(fl[8] == "3" and hist[0] > hist[2], "field: the harder a note was painted the more it is played", str(hist))
    ok(max(v for _, _, v in f) <= 0.8 and min(v for _, _, v in f) >= 0.05, "field: its notes are struck in a player's range")

    # DENSITY: the share of the steps, to the note; nested; back
    sc = field_pre() + PAINT + ["wait 4s", "mark d50", "set density0 0.5", "wait 8s", "mark d25", "set density0 0.25", "wait 8s", "mark d100", "set density0 1", "wait 8s"]
    a, tr = run(sc, "f2")
    m, s = marks(tr), by_step(notes(tr, "F"), step)

    def ph(lo, hi):
        return {k % 16: v for k, v in s.items() if lo <= k * step < hi}
    full, half, quarter, back = ph(0, m["d50"]), ph(m["d50"] + 4 * step, m["d25"]), ph(m["d25"] + 4 * step, m["d100"]), ph(m["d100"] + step, 1e12)
    ok(len(full) == 16 and len(half) == 8 and len(quarter) == 4, "field: DENSITY 50 is half the steps, 25 a quarter", "%d %d %d" % (len(full), len(half), len(quarter)))
    ok(set(quarter) <= set(half) and all(half[k][0] == full[k][0] for k in half), "field: a thinner phrase is out of the fuller one, note for note")
    ok(sum(1 for k in quarter if k % 2 == 0) >= 3, "field: the beats are the last to go", str(sorted(quarter)))
    ok(back == full, "field: back at 100 the phrase is whole again")

    # DRIFT
    for dr, hold in ((0.3, 4), (1.0, 1)):
        sc = field_pre(["set density0 0.6"]) + PAINT + ["wait 8s", "set drift0 %g" % dr, "wait 64s", "set drift0 0", "wait 12s"]
        a, tr = run(sc, "f3")
        a2, tr2 = run(sc, "f3b")
        P = {}
        for k, v in by_step(notes(tr, "F"), step).items():
            P.setdefault(k // 16, {})[k % 16] = v
        seq = [P[i] for i in range(3, 18)]
        changes = sum(1 for i in range(1, len(seq)) if seq[i] != seq[i - 1])
        ok(tr == tr2 and np.array_equal(a, a2), "field drift %g: the same dice, the same music" % dr)
        ok(changes >= 2 and changes <= len(seq) // hold + 1, "field drift %g: the phrase changes, and a change is heard %d times" % (dr, hold), "%d changes in %d phrases" % (changes, len(seq)))
        ok(P[max(P) - 1] == P[1], "field drift %g: at 0 it is the first phrase again" % dr)

    # the dice number
    sc = field_pre(["set density0 0.6"]) + PAINT + ["wait 8s", "mark n7", "set dice0 7", "wait 8s", "mark n1", "set dice0 1", "wait 8s"]
    a, tr = run(sc, "f4")
    m, s = marks(tr), by_step(notes(tr, "F"), step)
    one_, seven, again = ph(4 * step, m["n7"]), ph(m["n7"] + step, m["n1"]), ph(m["n1"] + step, 1e12)
    ok(one_ != seven and again == one_, "field: another dice number is another phrase, the first number the first phrase again")

    # STAY
    for stay, bars in ((0, 1), (2, 4)):
        a, tr = run(["set sound0 %d" % ix("GLASS KEYS"), "set mode 4", "set stay0 %d" % stay, "tap PART1", "wait 30"] + PAINT + ["mark let", "wait 30s", "print field 0"], "f5")
        last = max(x[0] for x in notes(tr, "F"))
        got = (last - marks(tr)["let"]) / (4 * BEAT)
        ok(0.6 * bars <= got <= 1.2 * bars and lines(tr, "field")[-1][8] == "0", "field: STAY %d BAR%s, and the paint is gone after about that" % (bars, "" if bars == 1 else "S"), "%.2f bars" % got)

    # RATE
    for rate, spb in ((0, 1), (2, 3), (3, 4), (5, 8)):
        a, tr = run(["set sound0 %d" % ix("GLASS KEYS"), "set mode 4", "set stay0 5", "set rate0 %d" % rate, "tap PART1", "wait 30"] + PAINT + ["wait 8s"], "f6")
        gap = float(np.median(np.diff([x[0] for x in notes(tr, "F")])))
        ok(abs(gap - BEAT / spb) <= 33, "field: RATE %d is %d step%s a beat" % (rate, spb, "" if spb == 1 else "s"), "%.0f frames" % gap)

    # TEMPO, while there is no loop
    a, tr = run(["set tempo 90"] + field_pre() + PAINT + ["wait 8s"], "f7")
    gap = float(np.median(np.diff([x[0] for x in notes(tr, "F")])))
    ok(abs(gap - SR * 60 / 90 / 2) <= 33, "field: with no loop it plays at the TEMPO", "%.0f frames" % gap)

    # beside a loop: on the loop's clock, a phrase of two rounds; it stops and starts with the loops
    G = "set sound0 %d" % ix("GLASS KEYS")
    loop2 = [G, "set sound1 %d" % ix("SUB PRESS"), "set stay0 5", "tap PART2", "wait 30", "tap REC", "wait 3", "key 5 100", "wait 200", "key 5 0", "wait 1797", "tap REC", "mark closed", "wait 500", "set mode 4", "tap PART1", "wait 20"]
    a, tr = run(loop2 + PAINT + ["wait 12s", "print st", "mark stop", "tap PLAY", "wait 3s", "mark play", "tap PLAY", "wait 5s"], "f8")
    m = marks(tr)
    ln = int(lines(tr, "st")[-1][5])
    L, f = notes(tr, "L", 1), notes(tr, "F", 0)
    st8 = ln / 8
    ok(ln > 0 and int(lines(tr, "st")[-1][7]) == 4, "field: (the loop beside it is four beats)", str(ln))
    before = [x for x in f if x[0] < m["stop"]]
    spread = {round(((x[0] - L[0][0]) / st8) % 1, 2) for x in before}
    ok(len(before) > 30 and len(spread) == 1, "field: beside a loop its steps are the loop's eighths", str(spread))
    P = {}
    for x in before:
        k = int(round((x[0] - L[0][0]) / st8))
        P.setdefault(k // 16, {})[k % 16] = x[1]
    whole = [P[i] for i in sorted(P) if len(P[i]) == 16]
    ok(len(whole) >= 2 and whole[0] == whole[-1], "field: its phrase is two rounds of a four-beat loop")
    ok(not [x for x in f if m["stop"] + 600 < x[0] < m["play"]], "field: PLAY stops it with the loops")
    f2, L2 = [x for x in f if x[0] > m["play"]], [x for x in L if x[0] > m["play"]]
    ok(len(f2) > 10 and round(((f2[0][0] - L2[0][0]) / st8) % 1, 2) in spread, "field: and starts it with them, on their beat again")

    # mute; a first loop over a field is whole bars and holds the field's notes as they were heard; the field is spent
    sc = field_pre(["set density0 0.6"]) + PAINT + ["wait 4s", "mark mute"] + fx_tap("PART1") + ["wait 3s", "mark unmute"] + fx_tap("PART1") \
        + ["wait 4s", "mark rec", "tap REC", "wait 7700", "mark recend", "tap REC", "wait 13s", "print st", "print field 0", "mark end"]
    a, tr = run(sc, "f9")
    m, f, L = marks(tr), notes(tr, "F"), notes(tr, "L")
    ok(not [x for x in f if m["mute"] + 2000 < x[0] < m["unmute"]] and [x for x in f if m["unmute"] < x[0] < m["rec"]], "field: a muted part's field is quiet, and comes back")
    st = lines(tr, "st")[-1]
    ok(int(st[5]) == int(round(16 * BEAT)) and st[7] == "16", "field: a first loop recorded over it is whole bars of its tempo", " ".join(st[4:10]))
    rec = [x for x in f if x[0] >= m["rec"]]
    ln = int(st[5])
    r0 = [x for x in L if L[0][0] <= x[0] < L[0][0] + ln - 64] if L else []
    same = len(r0) == len(rec) and all(a_[1] == b_[1] and a_[0] - b_[0] == ln and abs(a_[2] - b_[2]) < 0.01 for a_, b_ in zip(r0, rec))
    ok(len(rec) >= 15 and same, "field: the layer has the notes the field played, where it played them", "%d and %d" % (len(r0), len(rec)))
    ok(lines(tr, "field")[-1][8] == "0" and not [x for x in f if x[0] > L[0][0]], "field: and the loop plays on in its place")

    # beside a loop: REC on the field's part writes it down next to the loop; new paint plays over it; FX + REC takes
    # the field first and the loop second
    sc = loop2[:2] + ["set density0 0.7"] + loop2[2:] + PAINT + ["wait 5200", "mark rec", "tap REC", "wait 3900", "mark recend", "tap REC", "wait 9s", "print st", "print field 0", "mark again"] \
        + PAINT + ["wait 4s", "print field 0", "mark c1"] + fx_tap("REC") + ["wait 2s", "print st", "print field 0", "mark c2"] + fx_tap("REC") + ["wait 2s", "print st"]
    a, tr = run(sc, "f10")
    m, f, L, sts, fls = marks(tr), notes(tr, "F", 0), notes(tr, "L", 0), lines(tr, "st"), lines(tr, "field")
    ln = int(sts[0][12])
    ok(ln == 2 * int(sts[0][5]) and fls[0][8] == "0", "field: written down beside a loop it is as long as two of its rounds, and spent", str(ln))
    rec = [x for x in f if m["rec"] <= x[0] < m["again"]]
    r0 = [x for x in L if L[0][0] <= x[0] < L[0][0] + ln] if L else []
    ok(len(rec) >= 6 and [(x[0] - ln, x[1]) for x in r0] == [(x[0], x[1]) for x in rec], "field: note for note, on the same steps", "%d and %d" % (len(r0), len(rec)))
    ok(fls[1][8] == "3" and len([x for x in f if m["again"] < x[0] < m["c1"]]) >= 6, "field: new paint plays over the part's loop")
    ok(fls[2][8] == "0" and sts[1][11] == "2" and [x for x in L if m["c1"] + 3000 < x[0] < m["c2"]], "field: FX + REC takes the field, the loop stays")
    ok(sts[2][11] == "0" and not [x for x in L if x[0] > m["c2"] + 3000], "field: FX + REC again clears the part")


# ------------------------------------------------------------------------------------------------- MOTION ----
# ---------------------------------------------------------------------------------------------------- EAR ----
LINE = [7, 9, 11, 14, 11, 9, 7]                     # C D E G E D C, one key after another
LINE_NOTES = [53 + k for k in LINE]


def paint_line(keys, gap=220, vel=100):
    sc = []
    for k in keys:
        sc += ["key %d %d" % (k, vel), "wait %d" % (gap - 60), "key %d 0" % k, "wait 60"]
    return sc


def steps_of(seq):
    """the two-note steps of a line played round and round"""
    return {(seq[i], seq[(i + 1) % len(seq)]) for i in range(len(seq))}


def check_ear():
    # a line painted one note after another: the field goes on the way the player went (dicebox's ear); the same
    # notes struck together have no order and are picked by weight, as before
    a, tr = run(field_pre() + paint_line(LINE) + ["mark painted", "wait 16s"], "e1")
    m = marks(tr)
    f = [n for fr, n, _ in notes(tr, "F") if fr > m["painted"]]
    mine = steps_of(LINE_NOTES)
    share = sum(1 for i in range(len(f) - 1) if (f[i], f[i + 1]) in mine) / max(1, len(f) - 1)
    chord = []
    for k in sorted(set(LINE)):
        chord.append("key %d 100" % k)
    a2, tr2 = run(field_pre() + chord + ["wait 300"] + ["key %d 0" % k for k in sorted(set(LINE))] + ["mark painted", "wait 16s"], "e2")
    m2 = marks(tr2)
    f2 = [n for fr, n, _ in notes(tr2, "F") if fr > m2["painted"]]
    share2 = sum(1 for i in range(len(f2) - 1) if (f2[i], f2[i + 1]) in mine) / max(1, len(f2) - 1)
    ok(len(f) >= 60 and share >= 0.9, "ear: a line painted note after note, the field steps as the player stepped", "%.0f%% of %d steps" % (share * 100, len(f) - 1))
    ok(share2 <= 0.7, "ear: the same notes struck at once are picked by weight, in no order", "%.0f%% of its steps are the line's" % (share2 * 100))
    ok(len(set(f)) == 4, "ear: every painted note is played", str(sorted(set(f))))
    # it is not the line played back: it joins the player's steps in new ways
    runs = {tuple(f[i:i + 5]) for i in range(len(f) - 4)}
    played = {tuple((LINE_NOTES * 3)[i:i + 5]) for i in range(len(LINE_NOTES))}
    new = len(runs - played)
    ok(new >= 3, "ear: and it is not the line played back: five-note runs of its own", "%d of %d runs are new" % (new, len(runs)))
    # DRIFT 0: the same phrase every time round; the same paint and dice: the same music
    step = BEAT / 2
    s = by_step([x for x in notes(tr, "F") if x[0] > m["painted"]], step)
    P = {}
    for k, v in s.items():
        P.setdefault(k // 16, {})[k % 16] = v
    whole = [P[i] for i in sorted(P) if len(P[i]) == 16]
    ok(len(whole) >= 3 and all(p == whole[1] for p in whole[1:]), "ear: at DRIFT 0 the phrase of two bars repeats")
    a3, tr3 = run(field_pre() + paint_line(LINE) + ["mark painted", "wait 16s"], "e3")
    ok(np.array_equal(a, a3), "ear: the same line painted again, the same music")
    # a field cleared and painted again forgets the old line
    sc = field_pre() + paint_line(LINE) + ["wait 2s"] + fx_tap("REC") + ["wait 500"] + paint_line([14, 7, 2]) + ["mark again", "wait 8s"]
    a4, tr4 = run(sc, "e4")
    f4 = [n for fr, n, _ in notes(tr4, "F") if fr > marks(tr4)["again"]]
    ok(f4 and set(f4) <= {67, 60, 55}, "ear: FX + REC clears the line with the paint", str(sorted(set(f4))))


def check_motion():
    """GLIDE: a note slides in from the part's last one; VIBRATO and TREMOLO come in after DELAY"""
    sq = ix("SQUEEZEBOX")                    # held, poly, no glide or vibrato of its own
    hz = 440 * 2 ** ((67 - 69) / 12)

    def two(extra):
        s = ["set sound0 %d" % sq] + extra + ["wait 50"] + finger(60) + ["wait 500"] + lift(60) + ["wait 1500", "mark b"] \
            + finger(67) + ["wait 2500"] + lift(67) + ["wait 300"]
        a, tr = run(s, "motion")
        b = [int(l.split()[1]) for l in tr if l.startswith("on")][1]
        return a.mean(axis=1), b

    def win(m, b, t0, t1):
        return m[b + int(t0 * SR):b + int(t1 * SR)]

    def cents(f):
        return 1200 * np.log2(f / hz)

    def pitch(x):                            # (near the note: its octaves are no answer here)
        return globals()["pitch"](x, hz * 0.6, hz * 1.5)

    m, b = two([])
    ok(abs(cents(pitch(win(m, b, 0.01, 0.07)))) < 10, "motion: GLIDE 0, a note starts on its pitch", "%.1f c" % cents(pitch(win(m, b, 0.01, 0.07))))
    m, b = two(["set porta0 0.5"])
    e, l = cents(pitch(win(m, b, 0.01, 0.07))), cents(pitch(win(m, b, 0.7, 0.8)))
    ok(e < -150 and abs(l) < 8, "motion: GLIDE 50, a note slides in from the part's last one, a second and a half later too",
       "%.0f c, then %.1f c" % (e, l))
    st = [cents(pitch(win(m, b, t, t + 0.05))) for t in np.arange(0.0, 0.6, 0.05)]
    # (up to the note, every step higher; there, within a few cents of it: two detuned saws beat, and the pitch read off
    # them wanders by a cent or two)
    k = next((i for i, c in enumerate(st) if abs(c) < 5), len(st))
    ok(k < len(st) and all(st[i + 1] >= st[i] - 3 for i in range(k)) and all(abs(c) < 6 for c in st[k:]),
       "motion: and it slides one way, no overshoot", " ".join("%.0f" % c for c in st))

    m, b = two(["set vib0 0.7", "set vdelay0 0.5"])
    pre = [cents(pitch(win(m, b, t, t + 0.05))) for t in np.arange(0.1, 0.55, 0.05)]
    post = [cents(pitch(win(m, b, t, t + 0.04))) for t in np.arange(1.0, 2.2, 0.03)]
    ok(max(abs(c) for c in pre) < 6, "motion: VIBRATO waits for DELAY (0.6 s)", "%.1f c" % max(abs(c) for c in pre))
    ok(max(post) - min(post) > 50, "motion: then it sways", "%.0f c either way" % ((max(post) - min(post)) / 2))
    m, b = two(["set vib0 0.7", "set vdelay0 0"])
    early = [cents(pitch(win(m, b, t, t + 0.04))) for t in np.arange(0.3, 1.2, 0.03)]
    ok(max(early) - min(early) > 50, "motion: DELAY 0, it sways almost at once", "%.0f c" % ((max(early) - min(early)) / 2))

    m2, b2 = two([])                         # (the sound's own beating, for comparison)
    r0, r1 = wobble(win(m2, b2, 0.08, 0.34), 441), wobble(win(m2, b2, 0.9, 2.2), 441)
    m, b = two(["set trem0 0.8", "set vdelay0 0.3"])
    w0, w1 = wobble(win(m, b, 0.08, 0.34), 441), wobble(win(m, b, 0.9, 2.2), 441)
    ok(w0 < r0 * 1.15 + 0.01 and w1 > r1 * 2.0, "motion: TREMOLO waits for DELAY, then the level pulses",
       "%.3f then %.3f (without it %.3f, %.3f)" % (w0, w1, r0, r1))
    lv = [rms(win(m, b, t, t + 0.02)) for t in np.arange(0.9, 2.2, 0.02)]
    ok(min(lv) < 0.45 * max(lv), "motion: TREMOLO 80 dips the level deep", "%.2f" % (min(lv) / max(lv)))


# ------------------------------------------------------------------------------------- adversarial QA ----
def held_after(tr):
    """the notes still sounding at the last 'print voices' (a loop's or not)"""
    return int(lines(tr, "voices")[-1][2])


def check_qa():
    pad = "set sound0 %d" % ix("SWELL PAD")                  # (a sound that holds as long as the note does)
    # MPE changed in SETUP while a note is held: the note-off comes the other way (pad <-> keyboard), the note must end
    _, tr = run([pad, "wait 50"] + finger(60, 100, 80) + ["wait 300", "set mpe 2", "wait 30"] + lift(60) + ["wait 4s", "print voices"], "qa_mpe1")
    ok(held_after(tr) == 0, "qa: a pad's note held while MPE goes OFF ends when the finger lifts", " ".join(lines(tr, "voices")[-1]))
    _, tr = run([pad, "wait 50", "midi 0x90 62 100", "wait 300", "set mpe 1", "wait 30", "midi 0x80 62 0", "wait 4s", "print voices"], "qa_mpe2")
    ok(held_after(tr) == 0, "qa: a keyboard's note held while MPE goes EVERY CHANNEL ends when the key comes up", " ".join(lines(tr, "voices")[-1]))

    # ALL NOTES OFF (CC 123, a DAW's stop, on any channel) lets held notes go; the field and the latched effects stay
    sc = field_pre() + PAINT + ["wait 200", "btn FX 1", "key 0 100", "wait 30", "key 0 0", "wait 30", "key 0 100", "wait 30",
                                "key 0 0", "btn FX 0", "wait 100"] + finger(67, 100, 80) + ["wait 200", "midi 0xB1 123 0",
                                "wait 4s", "print field 0", "print voices", "print fx"] + finger(69, 100, 80) + ["wait 300"]
    _, tr = run(sc, "qa_cc123")
    fl = lines(tr, "field")[-1]
    live = [v for v in " ".join(lines(tr, "voices")[-1]).split("|")[1:] if v.split()[2] == "0"]
    fx = lines(tr, "fx")[-1]
    ok(int(fl[8]) >= 3 and not live, "qa: ALL NOTES OFF ends a held finger but keeps the field", " ".join(fl[:9]))
    ok(int(fx[5], 16) & 1, "qa: and keeps the latched effect", " ".join(fx))

    # SHAPE: the pad bends the keys' notes while a layer is written, and the way to play changes before the finger
    # lifts: the layer must play back as it was played (its note starts unbent every round, not with the last bend)
    sc = ["set sound0 %d" % ix("SAW HERO"), "set bend 4", "tap PART1", "wait 50", "tap REC", "key 7 100", "wait 1500",
          "key 7 0", "tap REC", "wait 200", "set mode 2", "wait 50", "tap REC", "key 2 100", "wait 300"] + finger(60, 100, 100) \
        + ["midi 0xE1 0x55 0x42", "wait 400", "set mode 0", "wait 50", "key 2 0"] + lift(60) + ["wait 300", "tap REC", "mark go"] \
        + ["wait 25", "print voices"] * 120
    _, tr = run(sc, "qa_goff")
    starts = [int(l[1]) for l in lines(tr, "on") if l[3] == "55" and l[5] == "L"]
    first = []
    for v in lines(tr, "voices"):
        t = int(v[1])
        if any(0 < t - s0 < 4000 for s0 in starts):
            first += [float(x.split()[3]) for x in " ".join(v).split("|")[1:] if x.split()[1] == "55" and x.split()[2] == "1"]
    ok(len(starts) >= 2 and first and max(abs(x - 55.0) for x in first) < 0.05,
       "qa: a SHAPE layer cut by a change of the way to play starts unbent every round", str(first[:4]))

    # a first loop over a field waits for its bar; its field is taken (FX + REC) and another part's first loop, of a
    # free length, sets the length before the bar is up: the waiting one must fit that length, not drift against it
    sc = field_pre() + PAINT + ["wait 300", "tap REC", "wait 1000", "tap REC"] + fx_tap("REC") + ["tap PART2", "tap REC",
         "wait 450", "tap REC", "wait 3s", "print st"]
    _, tr = run(sc, "qa_lens")
    st = lines(tr, "st")[-1]
    m, l0, l1 = int(st[5]), int(st[12]), int(st[18])
    ok(m > 0 and l0 > 0 and l1 > 0 and l0 % m == 0 and l1 % m == 0, "qa: two first loops recorded at once share one length", " ".join(st[4:]))

    # the keys and the loop buttons are read in the 1 kHz tick (app_tick), not in the main loop that waits a screen's
    # frame (~77 ms on the FM-1) between looks; the player's queue has one writer at a time: the tick, or the main loop
    # with the tick locked out (fa_post). The simulator's main loop never waits, so this is checked in the source
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), open(os.path.join(APP, "app.c")).read(), flags=re.S)
    fn, where = None, {}
    for ln in src.split("\n"):
        d = re.match(r"(?:static\s+)?[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;]*$", ln)
        if d and not ln.startswith((" ", "#", "}")):
            fn = d.group(1)
        for call in ("fpp_post", "touch_poll", "touch_keys", "plat_buttons"):
            if call + "(" in ln:
                where.setdefault(call, set()).add(fn)
    tick = "#define APP_TICK" in open(os.path.join(APP, "app.h")).read()
    ok(tick and where.get("fpp_post") == {"app_tick", "fa_post"} and where.get("touch_poll") == {"app_tick"}
       and where.get("touch_keys") == {"app_tick"}, "qa: the keys and the loop buttons are read in the tick; the main loop posts locked", str(where))


# ------------------------------------------------------------------------------------------------ the Lightpad ----
# Touches shaped as a ROLI Lightpad that FINGERPAINT set up sends them (fpm_pad.c): a finger a channel from 2, glide 48
# semitones, the slide measured from where the finger landed (64 there, a pad's height about 56 steps), and at every
# touch the bend, the slide and the pressure first, then the note. The targets are those of the overhaul's plan (7.1).
LP = ["set pad_link 1", "set slide_rel 1", "set slide_abs 0"]
MORPH = ("CHIP KEYS", "SYNC HERO", "VOWELS", "CHAOS", "EMBERS", "GLASS KEYS")   # (slide moves through waves, not only brighter)


def lp_touch(ch, note, vel, press, cc=64, bend=8192, how="pad"):
    return ["%s %d %d %d" % (how, 0xE0 + ch, bend & 127, bend >> 7), "%s %d 74 %d" % (how, 0xB0 + ch, cc),
            "%s %d %d 0" % (how, 0xD0 + ch, press), "%s %d %d %d" % (how, 0x90 + ch, note, vel)]


def lp_snd(name, extra=()):
    return ["set sound0 %d" % ix(name), "sel 0", "set space0 0"] + LP + list(extra) + ["wait 50"]


def lp_level(a, t0, t1):
    return db(rms(a.mean(axis=1)[int(t0 * SR):int(t1 * SR)]))


def lp_strike(name, ch=1):
    out, n = [], 36 if name.startswith("KIT") else 60          # (a kit: its kick, in the 4 x 4's corner)
    for vel, pr in ((20, 8), (127, 70)):
        a, _ = run(lp_snd(name) + lp_touch(ch, n, vel, pr) + ["wait 400", "pad %d %d 64" % (0x80 + ch, n), "wait 600"], "lp_s")
        out.append(lp_level(a, 0.08, 0.40))
    return out[1] - out[0]


def lp_bloom(name, ch=1, how="pad"):
    out = []
    for top in (8, 127):                      # leaning in against not: the same soft touch, at the same moment
        s = lp_snd(name) + lp_touch(ch, 60, 30, 8, how=how)
        s += ["wait 20\n%s %d %d 0" % (how, 0xD0 + ch, 8 + (top - 8) * (i + 1) // 40) for i in range(40)]
        s += ["wait 300", "%s %d 60 64" % (how, 0x80 + ch), "wait 500"]
        a, _ = run(s, "lp_b")
        out.append(lp_level(a, 0.95, 1.15))
    return out[1] - out[0]


def bands(x):
    sp = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2
    f = np.fft.rfftfreq(len(x), 1 / SR)
    e = np.array([10 * np.log10(sp[(f >= lo) & (f < lo * 1.26)].sum() + 1e-12) for lo in 100 * 1.26 ** np.arange(18)])
    return e - e.max()


def lp_slide(name, ch=1, how="pad", steps=56):
    """slide over a pad's height: (how far the brightness moved, in octaves; how far the spectrum moved, dB a band)"""
    s = lp_snd(name) + lp_touch(ch, 60, 80, 40, how=how) + ["wait 500"]
    s += ["wait 20\n%s %d 74 %d" % (how, 0xB0 + ch, 64 + steps * (i + 1) // 15) for i in range(15)]
    s += ["wait 500", "%s %d 60 64" % (how, 0x80 + ch), "wait 300"]
    a, _ = run(s, "lp_l")
    m = a.mean(axis=1)
    x0, x1 = m[int(0.3 * SR):int(0.5 * SR)], m[int(0.9 * SR):int(1.1 * SR)]
    b0, b1 = bands(x0), bands(x1)
    k = (b0 > -50) | (b1 > -50)
    return float(np.log2(max(centroid(x1), 1) / max(centroid(x0), 1))), float(np.abs(b0 - b1)[k].mean())


def lp_glide(name, ch=1, how="pad"):
    """a finger that lands on note 57 and moves one pad to the right: the pitch the engine plays then, in semitones"""
    b = 8192 + round(8192 / 48)
    s = lp_snd(name) + lp_touch(ch, 57, 80, 40, how=how) + ["wait 300", "print voices", "%s %d %d %d" % (how, 0xE0 + ch, b & 127, b >> 7),
                                                             "wait 300", "print voices", "%s %d 57 64" % (how, 0x80 + ch), "wait 100"]
    _, tr = run(s, "lp_g")
    p = [float(" ".join(v).split("|")[1].split()[3]) for v in lines(tr, "voices") if "|" in " ".join(v)]
    return p[1] - p[0] if len(p) == 2 else 0.0


def lp_lift(name, ch=1):
    """how long it rings after the finger leaves fast (127), and slowly (8)"""
    out = []
    for lv in (127, 8):
        a, _ = run(lp_snd(name) + lp_touch(ch, 60, 90, 50) + ["wait 600", "pad %d 60 %d" % (0x80 + ch, lv), "wait 3000"], "lp_r")
        m = a.mean(axis=1)
        ref, w, t = rms(m[int(0.4 * SR):int(0.6 * SR)]), 441, 3.0
        for i in range(int(0.65 * SR), len(m) - w, w):
            if rms(m[i:i + w]) < ref * 0.0316:
                t = i / SR - 0.65
                break
        out.append(t)
    return out


def check_lightpad():
    mel = [n for n in NAMES if not n.startswith("KIT")]
    r = {n: lp_strike(n) for n in NAMES}
    w = max(r, key=r.get)
    ok(r[w] <= 12, "lightpad: the lightest touch (20) is at most 12 dB under the hardest, every sound", "%s %.1f dB" % (w, r[w]))
    r = {n: lp_bloom(n) for n in mel}
    w = min(r, key=r.get)
    ok(r[w] >= 9, "lightpad: leaning in swells a soft note by 9 dB or more, every melodic sound", "%s %.1f dB" % (w, r[w]))
    r = {n: lp_slide(n) for n in mel}
    bad = [n for n in mel if not (r[n][0] >= 1.0 or (n in MORPH and r[n][1] >= 6))]
    ok(not bad, "lightpad: slide over a pad brightens by an octave (a wave sound: changes its wave), every melodic sound",
       " ".join("%s %.2f oct %.1f dB" % (n, r[n][0], r[n][1]) for n in bad))
    r = {n: lp_glide(n) for n in mel}
    w = max(r, key=lambda n: abs(r[n] - 1))
    ok(abs(r[w] - 1) <= 0.05, "lightpad: glide across a pad is a semitone within 5 cents, every melodic sound", "%s %.0f cents" % (w, 100 * r[w]))
    r = {n: lp_lift(n) for n in mel}
    bad = [n for n in mel if r[n][1] < 2 * r[n][0]]
    ok(not bad, "lightpad: a slow lift rings at least twice as long as a fast one, every melodic sound",
       " ".join("%s %.2f/%.2f s" % (n, r[n][0], r[n][1]) for n in bad))
    # a drum held and flicked off is choked; tapped, it rings (the kick of KIT 808: note 36)
    rings = []
    for hold, lv in ((600, 127), (600, 8), (60, 127)):
        a, _ = run(lp_snd("KIT 808") + lp_touch(1, 36, 110, 30) + ["wait %d" % hold, "pad 0x81 36 %d" % lv, "wait 1200"], "lp_d")
        rings.append(lp_level(a, hold / 1000 + 0.25, hold / 1000 + 0.45))
    ok(rings[0] < rings[1] - 12 and rings[2] > rings[0] + 12, "lightpad: a held drum flicked off is choked, a tap rings",
       "flicked %.1f, slow %.1f, tapped %.1f dB" % tuple(rings))
    # a pad left in single-channel mode (every finger on channel 1) still glides, swells and slides
    g, bl, sl = lp_glide("SAW HERO", 0), lp_bloom("SAW HERO", 0), lp_slide("SAW HERO", 0)
    ok(abs(g - 1) <= 0.05 and bl >= 9 and sl[0] >= 1, "lightpad: a pad in single-channel mode still glides, swells and slides",
       "glide %.0f cents, swell %.1f dB, slide %.2f oct" % (100 * g, bl, sl[0]))
    # the grid: the kit part 4 x 4 from C1 (36) in the bottom left, four a row, as the pad lays its drums; a melodic part
    # 5 x 5 from the key's C3, a semitone to the right, five up (or the scale only, when PAD NOTES says so)
    _, tr = run(["set sound0 %d" % ix("KIT 808"), "set sound1 %d" % ix("GLASS KEYS"), "set key 2", "set scale 1",
                 "set grid_oct 0"] + LP + ["sel 0", "wait 20", "print grid 0", "sel 1", "wait 20", "print grid 1",
                 "set pad_notes 1", "wait 20", "print grid 1"], "lp_grid")
    gl = [" ".join(l) for l in lines(tr, "grid")]
    want_kit = list(range(36, 52))
    want_all = [50 + c + 5 * r for r in range(5) for c in range(5)]
    def grid_of(l):
        h, n = l.split("|")
        return [int(x) for x in h.split()[3:4] + h.split()[5:9]], [int(x) for x in n.split()]
    k, kn = grid_of(gl[0]); m, mn = grid_of(gl[1]); h, hn = grid_of(gl[2])
    ok(k == [4, 4, 0, 0, 0] and kn == want_kit, "lightpad: the kit is the pad's 4 x 4, 36 in the bottom left, four a row", gl[0])
    ok(m == [5, 5, 0, 2, 0] and mn == want_all, "lightpad: a melodic part is the pad's 5 x 5 from the key's C3, five a row", gl[1])
    ok(h[:3] == [5, 5, 1] and all(fpp_in_scale_ok(n, 2) for n in hn) and hn[0] == 50, "lightpad: PAD NOTES lays out the scale only (the pad's hide mode)", gl[2])
    # each of the sixteen squares plays its own drum
    s = ["set sound0 %d" % ix("KIT 808")] + LP + ["sel 0", "wait 20"]
    for i in range(16):
        s += lp_touch(1, 36 + i, 100, 20) + ["wait 60", "pad 0x81 %d 64" % (36 + i), "wait 60"]
    _, tr = run(s, "lp_16")
    got = [n for _, n, _ in notes(tr, "T", 0)]
    ok(got == want_kit, "lightpad: each of the 4 x 4's squares plays its own drum", str(got))
    # the side button: the next part, round and round, and the grid follows (the kit 4 x 4, the rest 5 x 5)
    s = ["set sound0 %d" % ix("GLASS KEYS"), "set sound1 %d" % ix("SUB PRESS"), "set sound2 %d" % ix("SAW HERO"),
         "set sound3 %d" % ix("KIT 808")] + LP + ["sel 0", "wait 20"]
    for i in range(5):
        s += lp_touch(1, 60, 100, 20) + ["wait 50", "pad 0x81 60 64", "print grid %d" % ((i) & 3), "side", "wait 50"]
    _, tr = run(s, "lp_side")
    parts = [p for _, p in [(l.split()[1], int(l.split()[2])) for l in tr if l.startswith("on ")]]
    grids = [int(l[3]) for l in lines(tr, "grid")]
    ok(parts == [0, 1, 2, 3, 0] and grids == [5, 5, 5, 4, 5], "lightpad: the side button goes to the next part, the grid with it",
       "parts %s grids %s" % (parts, grids))
    # ARP held: notes ring on after the finger lets go, until ARP comes up
    a, _ = run(lp_snd("SAW HERO") + ["sustain 1"] + lp_touch(1, 60, 100, 60) + ["wait 300", "pad 0x81 60 100", "wait 700",
               "sustain 0", "wait 1000"], "lp_sus")
    on, off = lp_level(a, 0.75, 0.95), lp_level(a, 1.85, 2.0)
    ok(on > -35 and off < on - 30, "lightpad: under SUSTAIN a note rings on after the finger, and ends when it comes up",
       "%.1f dB held, %.1f dB after" % (on, off))


def fpp_in_scale_ok(note, key, iv=(0, 2, 3, 5, 7, 8, 10)):   # (scale 1: minor)
    return (note - key) % 12 in iv


def check_pad():
    """fpm_pad.c: the ROLI settings messages byte for byte against ones captured from ROLI's own software, the link's
    handshake, the reading back, the side button (fm1/test/padtest.c)"""
    exe = os.path.join(OUT, "padtest")
    cc = os.environ.get("CC", "cc")
    r = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-o", exe, os.path.join(HERE, "padtest.c"),
                        os.path.join(APP, "fpm_pad.c")], capture_output=True, text=True)
    ok(r.returncode == 0 and not r.stderr.strip(), "pad: the pad's code builds without a warning", r.stderr[:300])
    if r.returncode:
        return
    r = subprocess.run([exe], capture_output=True, text=True)
    for ln in r.stdout.splitlines():
        if ln.startswith(("ok ", "FAIL ")):
            name = ln.split(None, 1)[1].strip()
            ok(ln.startswith("ok "), name if name.startswith("pad:") else "pad: " + name)
    ok(r.returncode == 0, "pad: every check of padtest passed", r.stdout[-300:])


def check_grid():
    """fpm_grid.c: FINGERPAINT GRID loaded into a pretend Lightpad's memory byte for byte, over USB-sized and
    Bluetooth-sized packets, with packets lost; it answers PING; screens go into its heap; the side button
    (fm1/test/gridtest.c)"""
    exe = os.path.join(OUT, "gridtest")
    cc = os.environ.get("CC", "cc")
    r = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-o", exe, os.path.join(HERE, "gridtest.c"),
                        os.path.join(APP, "fpm_pad.c"), os.path.join(APP, "fpm_grid.c")], capture_output=True, text=True)
    ok(r.returncode == 0 and not r.stderr.strip(), "grid: the pad program's loader builds without a warning", r.stderr[:300])
    if r.returncode:
        return
    r = subprocess.run([exe], capture_output=True, text=True)
    for ln in r.stdout.splitlines():
        if ln.startswith(("ok ", "FAIL ")):
            ok(ln.startswith("ok "), ln.split(None, 1)[1].strip())
    ok(r.returncode == 0, "grid: every check of gridtest passed", r.stdout[-300:])


# ------------------------------------------------------------------------------------------------ the effects ----
# Each of the sixteen punch-in effects, held on its key (FX + a white key) at the default DEPTH, over a loop and while
# the pad plays live: the moment must differ clearly from the same moment without it, frame by frame in its spectrum
# or its level (the 90th percentile of the frames' difference: a pump or a gate is in some frames, not all).
FX_KEYS = [0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26]
FX_NAMES = ["REPEAT 1", "REPEAT 1/2", "REPEAT 1/4", "RISE", "REVERSE", "TAPE STOP", "HALF", "DOUBLE", "WOBBLE", "CRUSH",
            "LOWPASS", "HIPASS", "GATE", "PUMP", "ECHO", "FREEZE"]


def fx_base():
    return ["set sound0 %d" % ix("KIT 808"), "set sound1 %d" % ix("GROWL BASS"), "set sound2 %d" % ix("GLASS KEYS"),
            "set tempo 120"] + LP + ["wait 50"]


def fx_hold(fx, press=None):
    if fx is None:
        return ["wait 1500"]
    o = ["btn FX 1", "key %d 100" % FX_KEYS[fx]] + (["kpress %d %d" % (FX_KEYS[fx], press)] if press is not None else [])
    return o + ["wait 1500", "key %d 0" % FX_KEYS[fx], "btn FX 0"]


def fx_loop(fx, press=None):
    s = fx_base() + ["sel 0", "wait 20", "tap REC", "wait 10"]
    for st in range(32):                     # two bars of kick, snare and hats, as fingers on the kit's 4 x 4
        hits = [42] + ([36] if st % 8 == 0 else []) + ([38] if st % 8 == 4 else [])
        s += ["pad %d %d 100" % (0x91 + i, n) for i, n in enumerate(hits)] + ["wait 60"]
        s += ["pad %d %d 64" % (0x81 + i, n) for i, n in enumerate(hits)] + ["wait 65"]
    return s + ["tap REC", "wait 2000", "mark fx"] + fx_hold(fx, press) + ["wait 1000"]


def fx_live(fx, press=None):
    s = fx_base() + ["sel 2", "wait 20", "pad 0xE1 0 64", "pad 0xB1 74 64", "pad 0xD1 60 0", "pad 0x91 60 90",
                     "pad 0x92 64 90", "pad 0x93 67 90", "wait 1500", "mark fx"]
    if fx is not None:
        s += ["btn FX 1", "key %d 100" % FX_KEYS[fx]] + (["kpress %d %d" % (FX_KEYS[fx], press)] if press is not None else [])
    for _ in range(12):
        s += ["pad 0x94 72 100", "wait 60", "pad 0x84 72 64", "wait 65"]
    if fx is not None:
        s += ["key %d 0" % FX_KEYS[fx], "btn FX 0"]
    return s + ["pad 0x81 60 64", "pad 0x82 64 64", "pad 0x83 67 64", "wait 800"]


def fx_apart(a, b, t0, t1):
    """how far apart two recordings are from t0 to t1: the 90th percentile of the frames' difference, in their
    spectrum (dB a sixth of an octave) or in their level (dB, 10 ms frames), whichever is larger"""
    x, y = a.mean(axis=1)[int(t0 * SR):int(t1 * SR)], b.mean(axis=1)[int(t0 * SR):int(t1 * SR)]
    w = 2048
    f = np.fft.rfftfreq(w, 1 / SR)
    def spec(z):
        o = []
        for i in range(len(z) // w):
            sp = np.abs(np.fft.rfft(z[i * w:(i + 1) * w] * np.hanning(w))) ** 2
            o.append([10 * np.log10(sp[(f >= lo) & (f < lo * 1.122)].sum() + 1e-10) for lo in 60 * 1.122 ** np.arange(48)])
        return np.maximum(np.array(o), -70)
    sd = float(np.percentile(np.abs(spec(x) - spec(y)).mean(1), 90))
    n = len(x) // 441
    env = lambda z: np.maximum(-60, 20 * np.log10(np.sqrt((z[:n * 441].reshape(n, 441) ** 2).mean(1)) + 1e-9))
    return max(sd, float(np.percentile(np.abs(env(x) - env(y)), 90)))


def check_fx():
    for name, fn in (("over a loop", fx_loop), ("while the pad plays", fx_live)):
        a0, tr0 = run(fn(None), "fx0")
        t = marks(tr0)["fx"] / SR
        r = []
        for i in range(16):
            a, _ = run(fn(i), "fx1")
            r.append(fx_apart(a, a0, t + 0.1, t + 1.4))
        w = int(np.argmin(r))
        ok(r[w] >= 7, "fx: each of the sixteen effects is clearly heard %s at the default DEPTH" % name, "%s %.1f dB" % (FX_NAMES[w], r[w]))
    # pressing on the effect's key takes it deeper than DEPTH (LOWPASS: the cutoff further down)
    a0, tr0 = run(fx_live(10), "fx0")
    a1, _ = run(fx_live(10, 127), "fx1")
    t = marks(tr0)["fx"] / SR
    d = fx_apart(a1, a0, t + 0.1, t + 1.4)
    ok(d >= 3 and lp_level(a1, t + 0.2, t + 1.4) < lp_level(a0, t + 0.2, t + 1.4), "fx: pressing on an effect's key takes it deeper", "%.1f dB" % d)


CHECKS = [("v09", check_v09), ("sounds", check_sounds), ("density", check_density), ("drift", check_drift), ("field", check_field), ("ear", check_ear), ("motion", check_motion), ("qa", check_qa), ("lightpad", check_lightpad), ("pad", check_pad), ("grid", check_grid), ("fx", check_fx)]

if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--v09":
        write_v09(sys.argv[2])
        sys.exit(0)
    clean = build()
    if sys.argv[1:] == ["--ref"]:
        write_ref()
        sys.exit(0)
    want = sys.argv[1:]
    for name, fn in CHECKS:
        if not want or any(w in name for w in want):
            fn()
    if not want:
        ok(clean, "the bench builds without a warning")
    print("check.py: %d checks, %d failed" % (ran, len(fails)))
    sys.exit(1 if fails else 0)
