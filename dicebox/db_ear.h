/* dicebox: the ear. A phrase learned from what was played, and played on in its style.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 * The instrument listens: what the player played is the model. There is no training and nothing to store beyond the
 * take itself. To choose what comes next, the ear looks through the take for the places where the same few notes
 * came just before, and takes what followed one of them. With a long context and one take that is the take itself;
 * with a shorter one it joins the player's own phrases where they cross, so every move it makes is a move the player
 * made (a variable-order Markov model, searched straight in the take, as in Pachet's Continuator; the same family
 * of models as Pearce's IDyOM, which predicts what a listener expects to hear next).
 *
 *   ear_corpus   the take: a symbol per event, in the order they were played (a note, a drum, a chord: anything that
 *                fits a byte; read with a stride, so it can be a field of the caller's own event structs). A loop's
 *                end runs on into its start.
 *   ear_hist     what the line being made has just played, newest last (ear_hear adds one; ear_prime starts it as
 *                the take had it before a place)
 *   ear_pick     the take's place whose event should come next: the caller plays that event (its note, how hard,
 *                how long: all of it is the player's). -1 when nothing fits.
 *
 * What the caller decides, through ear_ask:
 *   freedom      0..65536. At each step down from the longest context the take has, the ear goes one shorter with
 *                this chance, but never below one note of context: 0 follows the take wherever it can, and higher
 *                joins the player's phrases more freely, every two-note step still the player's own. 65536 forgets
 *                context altogether and picks from everything that fits, as often as each was played.
 *   weigh        how well the take's event at a place fits here, 0..256 (0: never): where in the bar it was played
 *                against where this one falls, whether it is in the chord that sounds now, whether its take still
 *                sounds. NULL: all fit the same. A good fit outranks a long context: when nothing that follows the
 *                context fits a quarter as well as the best the take has, the ear listens to less of it.
 *   avoid        a symbol to steer away from (the take's own one at this place, so that a change is a change): the
 *                ear listens to a shorter context where only that symbol follows the longer one, and gives it an
 *                eighth of its weight; it still comes when nothing else fits. -1: none.
 *   lane, a, b   the dice (db_dice.h): whose, which variation, which slot. The same three give the same pick.
 *
 * Cost: two passes over the take, each comparing up to EAR_ORDER symbols a place, and two calls of weigh a place.
 * For a 512-note take that is about 3,000 compares: once a note, at the rate notes are played, it is nothing. */
#pragma once
#include <stdint.h>
#include "db_dice.h"

#define EAR_ORDER 3                     /* the longest context: three notes before */

typedef struct {
    const uint8_t *sym;                 /* the first symbol */
    uint16_t stride;                    /* bytes from one symbol to the next (1: a plain array) */
    uint16_t n;                         /* how many */
    uint8_t loop;                       /* 1: the take is a loop, its last symbol runs on into its first */
} ear_corpus;

typedef struct {
    uint8_t h[EAR_ORDER];               /* a ring */
    uint8_t n, w;                       /* how many have been heard (up to EAR_ORDER), where the next goes */
} ear_hist;

typedef uint32_t (*ear_weigh)(void *ctx, int place);
typedef struct {
    uint32_t lane, a, b;
    uint32_t freedom;
    int avoid;
    ear_weigh weigh;
    void *ctx;
} ear_ask;

static inline uint8_t ear_sym(const ear_corpus *c, int place) { return c->sym[(uint32_t)place * c->stride]; }

static inline void ear_reset(ear_hist *e) { e->n = 0; e->w = 0; }
static inline void ear_hear(ear_hist *e, uint8_t s)
{
    e->h[e->w] = s;
    e->w = (uint8_t)((e->w + 1u) % EAR_ORDER);
    if (e->n < EAR_ORDER)
        e->n++;
}
/* the symbol heard `back` ago, 0 the newest */
static inline uint8_t ear_heard(const ear_hist *e, int back) { return e->h[(e->w + 2u * EAR_ORDER - 1u - (uint32_t)back) % EAR_ORDER]; }

/* the history as the take had it just before `place`: what a line that starts there has in its ears */
static inline void ear_prime(ear_hist *e, const ear_corpus *c, int place)
{
    ear_reset(e);
    int k = EAR_ORDER < c->n ? EAR_ORDER : (int)c->n - 1;
    for (int i = k; i >= 1; i--) {
        int j = place - i;
        if (j < 0) {
            if (!c->loop) continue;
            j += c->n;
        }
        ear_hear(e, ear_sym(c, j));
    }
}

/* how many of the symbols before `place` are the ones just heard, newest first (0..EAR_ORDER) */
static inline int ear_match(const ear_corpus *c, const ear_hist *e, int place)
{
    int k = 0;
    while (k < e->n && k < (int)c->n - 1) {
        int j = place - 1 - k;
        if (j < 0) {
            if (!c->loop) break;
            j += c->n;
        }
        if (ear_sym(c, j) != ear_heard(e, k))
            break;
        k++;
    }
    return k;
}

/* how well the take's event at `place` fits, as the caller says (0..256) */
static inline uint32_t ear_fit(const ear_ask *q, int place)
{
    uint32_t w = q->weigh ? q->weigh(q->ctx, place) : 64u;
    return w > 256u ? 256u : w;
}
/* and the weight it is picked with: an eighth of that for the symbol to avoid */
static inline uint32_t ear_w(const ear_corpus *c, const ear_ask *q, int place, uint32_t fit)
{
    return fit && q->avoid >= 0 && ear_sym(c, place) == (uint8_t)q->avoid ? (fit + 7u) >> 3 : fit;
}

/* What the take offers for each context length k: tot[k] the weight of the places whose context matches k symbols or
 * more, other[k] the part of it that is not the symbol to avoid, best[k] the best single fit among them (as the caller weighs it). The longest
 * context with any weight is returned (-1: nothing fits at all). */
typedef struct { uint32_t tot[EAR_ORDER + 1], other[EAR_ORDER + 1], best[EAR_ORDER + 1]; } ear_tally;
static inline int ear_weights(const ear_corpus *c, const ear_hist *e, const ear_ask *q, ear_tally *t)
{
    uint32_t at[EAR_ORDER + 1] = {0}, ot[EAR_ORDER + 1] = {0}, mx[EAR_ORDER + 1] = {0};
    int top = -1;
    for (int j = 0; j < (int)c->n; j++) {
        uint32_t f = ear_fit(q, j), w = ear_w(c, q, j, f);
        if (!w) continue;
        int k = ear_match(c, e, j);
        at[k] += w;
        if (q->avoid < 0 || ear_sym(c, j) != (uint8_t)q->avoid) ot[k] += w;
        if (f > mx[k]) mx[k] = f;
        if (k > top) top = k;
    }
    uint32_t s = 0, so = 0, m = 0;
    for (int k = EAR_ORDER; k >= 0; k--) {
        s += at[k]; so += ot[k]; if (mx[k] > m) m = mx[k];
        t->tot[k] = s; t->other[k] = so; t->best[k] = m;
    }
    return top;
}

/* The context length the ear listens to this time. It starts from the longest the take has and goes a step shorter
 *   - with chance `freedom` at each step, down to one note of context (every two-note step it plays is then one the
 *     player played); only at full freedom does it forget context altogether;
 *   - while nothing there fits a quarter as well as the best fit the take has anywhere: what the caller says fits
 *     (the place in the bar, the chord) outranks a long context, down to none;
 *   - while everything there is the symbol to avoid, down to one note of context. */
static inline int ear_order(const ear_ask *q, int top, const ear_tally *t)
{
    int o = top, floor = q->freedom >= 65536u || top < 1 ? 0 : 1;
    while (o > floor && dice_hit(q->lane ^ 0x4F524452u, q->a, q->b * 8u + (uint32_t)o, q->freedom))
        o--;
    while (o > 0 && t->best[o] * 4u < t->best[0])
        o--;
    while (o > floor && !t->other[o] && t->other[floor])
        o--;
    return o;
}

static inline int ear_pick(const ear_corpus *c, const ear_hist *e, const ear_ask *q)
{
    ear_tally t;
    int top = ear_weights(c, e, q, &t);
    if (top < 0)
        return -1;
    int o = ear_order(q, top, &t);
    uint32_t r = dice_roll(q->lane, q->a, q->b) % t.tot[o];
    for (int j = 0; j < (int)c->n; j++) {
        uint32_t w = ear_w(c, q, j, ear_fit(q, j));
        if (!w || ear_match(c, e, j) < o) continue;
        if (r < w) return j;
        r -= w;
    }
    return -1;                          /* (not reached: the weights are the same both times) */
}
