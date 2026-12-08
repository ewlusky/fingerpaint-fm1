/* dicebox: the dice core. Chance that can be kept, played again and cleared.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 * One header, plain C, whole numbers only (32-bit: no 64-bit multiply, no division by anything but a caller's own
 * number, no floats), nothing kept between calls except the small ring at the end. It is shared by PIKOVIBE, FMLOOP
 * and FINGERPAINT, on the FM-1 and on the VIBE FM (it was PIKOVIBE's pv_dice.h; the code is unchanged). The rest of
 * dicebox is built on it: db_ear.h (a phrase learned from what was played), db_harm.h (scales, chords, walks on the
 * Tonnetz), db_form.h (what repeats and what comes back). The copy in ewlusky/fingerpaint dicebox/ is the one to
 * change; the firmwares carry copies that dicebox/check.sh holds to it.
 *
 * The rule everything here follows: a roll is not drawn from a generator that moves on, it is worked out from where
 * it is asked. The same seed, lane, variation and step always give the same roll, so
 *   - a bar sounds the same every time it comes round, and jumping about in the loop cannot change it;
 *   - a new seed is the re-roll, the old seed is the way back, and "no chance" is simply not asking;
 *   - one lane (a key, a part, the ghost) can change without disturbing another.
 *
 *   seeds       dice_lane(seed, lane)                 a lane's own seed, from the master seed
 *   rolls       dice_roll / dice_u16 / dice_pick      the roll of (lane, a, b): a is usually the variation, b the step
 *               dice_hit(lane, a, b, p)               chance p of 65536: never at 0, always at 65536
 *   thinning    dice_rank(lane, a, i, n)              event i's rank among n: a shuffle of 0..n-1, the same every time
 *               dice_count(n, d) / dice_keep(...)     how many of n a density d of 65536 keeps: the ones ranked first.
 *                                                     More density adds to those already there; less takes the same
 *                                                     ones away, so a knob turned back restores exactly
 *   repeating   dice_var(cycle, hold)                 which variation plays in a cycle when each is held `hold` cycles:
 *                                                     a change heard twice is a part, heard once it is an accident
 *   wandering   dice_drift(lane, t)                   a value that moves smoothly and never repeats, for a chance that
 *                                                     breathes; t in 256ths of one move
 *   finds       dice_find_put / dice_find_get         the last seeds worth keeping, newest first
 *
 * Ideas taken, with thanks: seeds by lane and the repeat-before-change rule from Mr-Roboto's fm1-tangram (its
 * Legitimizer), density against probability and the finds from Vald Labs' Vekte and Ravik, chance by the beat and a
 * mover on it from Squarp's Hapax. The code is this project's own. */
#pragma once
#include <stdint.h>

#define DICEBOX_VERSION "1.0"

/* a 32-bit mix (the last step of MurmurHash3): every bit of x reaches every bit of the result */
static inline uint32_t dice_mix(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return x;
}

/* a lane's own seed */
static inline uint32_t dice_lane(uint32_t seed, uint32_t lane) { return dice_mix(seed ^ (lane * 0x9e3779b9u + 0x7f4a7c15u)); }

/* the roll of (lane, a, b): all 32 bits */
static inline uint32_t dice_roll(uint32_t lane, uint32_t a, uint32_t b)
{
    return dice_mix(dice_mix(lane ^ (a * 0x9e3779b1u + 0x3c6ef372u)) ^ (b * 0x85ebca77u + 0x165667b1u));
}
static inline uint32_t dice_u16(uint32_t lane, uint32_t a, uint32_t b) { return dice_roll(lane, a, b) >> 16; }   /* 0..65535 */
/* 1 with chance p of 65536 */
static inline int dice_hit(uint32_t lane, uint32_t a, uint32_t b, uint32_t p) { return dice_u16(lane, a, b) < p; }
/* one of 0..n-1, n up to 65536 */
static inline uint32_t dice_pick(uint32_t lane, uint32_t a, uint32_t b, uint32_t n) { return dice_u16(lane, a, b) * n >> 16; }

/* Event i's rank among the n events of variation a: 0 is the one kept longest. The ranks of 0..n-1 are a shuffle of
 * 0..n-1. It costs n rolls: for a bar's worth of events, at the rate of the steps, that is nothing. */
static inline uint32_t dice_rank(uint32_t lane, uint32_t a, uint32_t i, uint32_t n)
{
    uint32_t mine = dice_roll(lane, a, i), r = 0, j;
    for (j = 0; j < n; j++) {
        uint32_t o = j == i ? mine : dice_roll(lane, a, j);
        if (o > mine || (o == mine && j < i))
            r++;
    }
    return r;
}
/* how many of n (up to 65535) a density d of 65536 keeps: none at 0, all at 65536, and between them rounded up, so
 * the smallest density that is not nothing keeps one */
static inline uint32_t dice_count(uint32_t n, uint32_t d) { return d >= 65536u ? n : (n * d + 65535u) >> 16; }
static inline int dice_keep(uint32_t lane, uint32_t a, uint32_t i, uint32_t n, uint32_t d)
{
    return dice_rank(lane, a, i, n) < dice_count(n, d);
}

/* which variation plays in this cycle, when each one is held for `hold` cycles */
static inline uint32_t dice_var(uint32_t cycle, uint32_t hold) { return hold > 1u ? cycle / hold : cycle; }

/* a value 0..65535 that wanders: a new place to go to every 256 of t, eased there and away. The same lane and t are
 * the same value, so it can be played again; it never comes round */
static inline uint32_t dice_drift(uint32_t lane, uint32_t t)
{
    uint32_t i = t >> 8, f = t & 255u;
    uint32_t a = dice_u16(lane, 0x64726966u, i), b = dice_u16(lane, 0x64726966u, i + 1u);
    f = f * f * (768u - 2u * f) >> 8;                        /* 0..65533 of 65536, slow at both ends */
    return (a * (65536u - f) + b * f) >> 16;                 /* (a weighted mean of two 16-bit values: it fits 32 bits) */
}

/* The finds: the last seeds that were worth keeping (one that played for a while, one the player marked), so that a
 * good accident is never lost. Four bytes a find. */
#define DICE_FINDS 16u
typedef struct {
    uint32_t seed[DICE_FINDS];
    uint8_t n, w;
} dice_finds_t;
static inline void dice_find_put(dice_finds_t *f, uint32_t seed)   /* (the newest again: nothing to do) */
{
    if (f->n && f->seed[(f->w + DICE_FINDS - 1u) % DICE_FINDS] == seed)
        return;
    f->seed[f->w] = seed;
    f->w = (uint8_t)((f->w + 1u) % DICE_FINDS);
    if (f->n < DICE_FINDS)
        f->n++;
}
/* the find `back` places ago, 0 the newest; 1 when there was one, and *seed is it */
static inline int dice_find_get(const dice_finds_t *f, uint32_t back, uint32_t *seed)
{
    if (back >= f->n)
        return 0;
    *seed = f->seed[(f->w + 2u * DICE_FINDS - 1u - back) % DICE_FINDS];
    return 1;
}
