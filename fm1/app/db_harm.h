/* dicebox: harmony. Pitch-class sets, the nearest note that fits, and chords that walk the Tonnetz and come home.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 *   sets      a set of the twelve notes as twelve bits, C = bit 0: harm_has, harm_rot (transpose), harm_snap (the
 *             nearest note of a set, for a line that must stay in the chord or the scale)
 *   triads    the 24 major and minor triads, id = root * 2 + (minor), and the three moves of neo-Riemannian theory,
 *             each of which keeps two notes and moves the third by a step:
 *               P  parallel        C  <-> Cm    (the third moves a half step)
 *               L  leading tone    C  <-> Em    (the root moves a half step down to the leading tone)
 *               R  relative        C  <-> Am    (the fifth moves a whole step up)
 *             and the two-move chromatic mediants (C to Ab, E, A, Eb), which keep one note and slide two, and the
 *             two two-move fifths, LR and RL (C to G and C to F, Am to Dm and Am to Em): the moves of the key.
 *   walks     harm_walk: a progression of n chords that leaves a home triad and comes back to it, each change one of
 *             the moves of a style, never straight back, picked by the dice. It is planned backwards as well as
 *             forwards: a move is only taken if home can still be reached in the steps that are left, so the last
 *             chord is always one move from home and the loop closes without a jump (a Markov chain under a
 *             constraint, after Pachet and Roy). Gentle walks keep to R and L, which stay close to the key; strange
 *             ones take P and the mediants, the moves of film music and of Radiohead's chromatic turns.
 *   distance  harm_vl: how far the voices move from one triad to another, in half steps, the closest way.
 *
 * After Riemann, Cohn ("Neo-Riemannian Operations, Parsimonious Trichords, and Their Tonnetz Representations", 1998)
 * and Tymoczko. Whole numbers only, no tables to keep, nothing kept between calls. */
#pragma once
#include <stdint.h>
#include "db_dice.h"

/* ---- sets ---- */
static inline int harm_pc(int note) { return ((note % 12) + 12) % 12; }
static inline int harm_has(uint16_t pcs, int note) { return (pcs >> harm_pc(note)) & 1; }
static inline uint16_t harm_rot(uint16_t pcs, int k)
{
    k = harm_pc(k);
    return (uint16_t)(((pcs << k) | (pcs >> (12 - k))) & 0xFFFu);
}
/* the note of the set nearest to `note` (a tie goes down); the note itself when it is in the set or the set is empty */
static inline int harm_snap(int note, uint16_t pcs)
{
    if (!(pcs & 0xFFFu) || harm_has(pcs, note))
        return note;
    for (int d = 1; d <= 6; d++) {
        if (harm_has(pcs, note - d)) return note - d;
        if (harm_has(pcs, note + d)) return note + d;
    }
    return note;
}

/* ---- triads ---- */
#define HARM_NTRIAD 24
static inline int harm_triad(int root, int minor) { return harm_pc(root) * 2 + (minor ? 1 : 0); }
static inline int harm_root(int id) { return id >> 1; }
static inline int harm_minor(int id) { return id & 1; }
static inline uint16_t harm_triad_pcs(int id)
{
    int r = harm_root(id);
    return (uint16_t)((1u << r) | (1u << harm_pc(r + (harm_minor(id) ? 3 : 4))) | (1u << harm_pc(r + 7)));
}
static inline int harm_P(int id) { return id ^ 1; }
static inline int harm_L(int id) { return harm_minor(id) ? harm_triad(harm_root(id) + 8, 0) : harm_triad(harm_root(id) + 4, 1); }
static inline int harm_R(int id) { return harm_minor(id) ? harm_triad(harm_root(id) + 3, 0) : harm_triad(harm_root(id) + 9, 1); }

enum { HARM_P, HARM_L, HARM_R, HARM_PL, HARM_LP, HARM_PR, HARM_RP, HARM_LR, HARM_RL, HARM_NMOVE };
static inline int harm_move(int id, int m)
{
    switch (m) {
    case HARM_P: return harm_P(id);
    case HARM_L: return harm_L(id);
    case HARM_R: return harm_R(id);
    case HARM_PL: return harm_L(harm_P(id));        /* C -> Cm -> Ab */
    case HARM_LP: return harm_P(harm_L(id));        /* C -> Em -> E */
    case HARM_PR: return harm_R(harm_P(id));        /* C -> Cm -> Eb */
    case HARM_RP: return harm_P(harm_R(id));        /* C -> Am -> A */
    case HARM_LR: return harm_R(harm_L(id));        /* C -> Em -> G: up a fifth */
    default: return harm_L(harm_R(id));             /* C -> Am -> F: down a fifth */
    }
}

/* how far the voices of one triad move to the other's, in half steps, matched the closest way */
static inline int harm_vl(int a, int b)
{
    int x[3], y[3], best = 99;
    uint16_t pa = harm_triad_pcs(a), pb = harm_triad_pcs(b);
    for (int i = 0, k = 0; i < 12; i++) if ((pa >> i) & 1) x[k++] = i;
    for (int i = 0, k = 0; i < 12; i++) if ((pb >> i) & 1) y[k++] = i;
    static const uint8_t perm[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    for (int p = 0; p < 6; p++) {
        int s = 0;
        for (int i = 0; i < 3; i++) {
            int d = harm_pc(y[perm[p][i]] - x[i]);
            s += d > 6 ? 12 - d : d;
        }
        if (s < best) best = s;
    }
    return best;
}

/* ---- walks ---- */
/* a style: how likely each move is, 0..15 each (HARM_P first); how much more likely a chord of the home key is than
 * one outside it (0: no more, 7: eight times); and how likely going straight back is, against 4 for going on (0:
 * only when there is no other way) */
typedef struct { uint8_t w[HARM_NMOVE]; uint8_t inkey, back; } harm_style;
#define HARM_GENTLE ((harm_style){{1, 3, 4, 0, 0, 0, 0, 4, 4}, 7, 1})   /* the moves of the key, keeping to it */
#define HARM_STRANGE ((harm_style){{3, 2, 2, 3, 3, 2, 2, 0, 0}, 0, 0})  /* the parallel and the chromatic mediants */

/* the home key of a triad: the major scale on a major one, the natural minor on a minor one */
static inline uint16_t harm_key_pcs(int home) { return harm_rot(harm_minor(home) ? 0x5ADu : 0xAB5u, harm_root(home)); }

/* the move that undoes m: P, L and R undo themselves; PL and LP undo each other, PR and RP, LR and RL */
static inline int harm_inv(int m)
{
    static const uint8_t inv[HARM_NMOVE] = {HARM_P, HARM_L, HARM_R, HARM_LP, HARM_PL, HARM_RP, HARM_PR, HARM_RL, HARM_LR};
    return inv[m];
}

/* the fewest moves of the style from every triad to `home` (99: never) */
static inline void harm_dist(const harm_style *st, int home, uint8_t d[HARM_NTRIAD])
{
    for (int i = 0; i < HARM_NTRIAD; i++) d[i] = 99;
    d[home] = 0;
    for (int len = 0; len < HARM_NTRIAD; len++) {
        int more = 0;
        for (int i = 0; i < HARM_NTRIAD; i++) {
            if (d[i] != len) continue;
            for (int m = 0; m < HARM_NMOVE; m++) {
                if (!st->w[m]) continue;
                int j = harm_move(i, harm_inv(m));      /* j goes to i by m */
                if (d[j] > len + 1) { d[j] = (uint8_t)(len + 1); more = 1; }
            }
        }
        if (!more) break;
    }
}

/* Fill out[0..n-1] with a walk of n chords (n 1..32) from home, which closes back on home. lane and a are the dice:
 * the same lane, variation and style always give the same walk. */
static inline void harm_walk(uint32_t lane, uint32_t a, int home, int n, const harm_style *st, uint8_t *out)
{
    uint8_t d[HARM_NTRIAD];
    harm_dist(st, home, d);
    uint16_t key = harm_key_pcs(home);
    int cur = home, prev = -1;
    out[0] = (uint8_t)home;
    for (int s = 1; s < n; s++) {
        int left = n - s;                       /* moves left after this one, the closing one back to home among them */
        uint32_t wt[HARM_NMOVE], tot = 0;
        for (int pass = 0; pass < 2 && !tot; pass++)
            for (int m = 0; m < HARM_NMOVE; m++) {
                int j = harm_move(cur, m);
                wt[m] = 0;
                if (!st->w[m] || d[j] > left || j == cur) continue;
                if (!pass && j == prev && left > 1 && !st->back) continue;  /* not straight back while there is room */
                wt[m] = j == prev && left > 1 ? st->w[m] * st->back : j == home && left > 1 ? st->w[m] : st->w[m] * 4u;
                if (!wt[m] && pass) wt[m] = st->w[m];
                if (!(harm_triad_pcs(j) & ~key)) wt[m] *= 1u + st->inkey;
                tot += wt[m];
            }
        int next = cur;
        if (tot) {
            uint32_t r = (uint32_t)((dice_u16(lane ^ 0x57414C4Bu, a, (uint32_t)s) * (tot & 0xFFFFu)) >> 16);
            for (int m = 0; m < HARM_NMOVE; m++) {
                if (r < wt[m]) { next = harm_move(cur, m); break; }
                r -= wt[m];
            }
        }
        prev = cur;
        cur = next;
        out[s] = (uint8_t)cur;
    }
}
