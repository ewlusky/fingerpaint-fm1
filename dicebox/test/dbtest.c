/* dicebox on the bench: what each piece promises, measured on real music.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 *   cc -std=c99 -O2 -Wall -Wextra -o /tmp/dbtest dicebox/test/dbtest.c -lm && /tmp/dbtest
 *
 * The questions it answers are not "does the code run" but "is the result right":
 *   EAR      trained on three phrases of a tune, does it predict the fourth better than a model that only knows how
 *            often each note was played? does it keep the player's own moves (every two-note step it plays is one
 *            the player played) while copying fewer long runs as freedom rises? does a drum take keep its kick on the
 *            one when it improvises? is it the same every time it is asked the same?
 *   HARMONY  does every move keep two notes and move the third a step? does every walk close back on its home
 *            without a jump? are gentle walks closer to the key than strange ones?
 *   FORM     does the take return when it should, and does deja vu go round the ring?
 * The tunes are in the public domain (Beethoven's "Ode to Joy", "Frere Jacques"); the drum take is a two-bar funk
 * groove written for this test. */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../db_dice.h"
#include "../db_ear.h"
#include "../db_form.h"
#include "../db_harm.h"

static int fails, checks;
static void check(int ok, const char *what)
{
    checks++;
    if (!ok) { fails++; printf("  FAIL  %s\n", what); }
    else printf("  ok    %s\n", what);
}

/* ---- the material ---- */
static const uint8_t ODE[] = {                  /* phrases 1 to 3 */
    64, 64, 65, 67, 67, 65, 64, 62, 60, 60, 62, 64, 64, 62, 62,
    64, 64, 65, 67, 67, 65, 64, 62, 60, 60, 62, 64, 62, 60, 60,
    62, 62, 64, 60, 62, 64, 65, 64, 60, 62, 64, 65, 64, 62, 60, 62, 55};
static const uint8_t ODE4[] = {64, 64, 65, 67, 67, 65, 64, 62, 60, 60, 62, 64, 62, 60, 60};
static const uint8_t FRERE[] = {
    60, 62, 64, 60, 60, 62, 64, 60, 64, 65, 67, 64, 65, 67, 67, 69, 67, 65, 64, 60, 67, 69, 67, 65, 64, 60,
    60, 55, 60, 60, 55, 60};
enum { K, S, H, O, G };                         /* kick, snare, hat, open hat, ghost snare */
typedef struct { uint8_t sym, pos; } hit;
static const hit FUNK[] = {
    {K, 0}, {H, 0}, {H, 2}, {S, 4}, {H, 4}, {H, 6}, {G, 7}, {H, 8}, {K, 10}, {H, 10}, {S, 12}, {H, 12}, {H, 14}, {G, 15},
    {K, 16}, {H, 16}, {H, 18}, {K, 19}, {S, 20}, {H, 20}, {H, 22}, {H, 24}, {G, 25}, {K, 26}, {H, 26}, {S, 28}, {H, 28},
    {O, 30}};
#define NFUNK ((int)(sizeof FUNK / sizeof FUNK[0]))

/* ---- the ear's prediction, worked out exactly: the chance it gives symbol x next ---- */
static double ear_prob(const ear_corpus *c, const ear_hist *e, uint32_t freedom, uint8_t x)
{
    ear_ask q = {0, 0, 0, freedom, -1, NULL, NULL};
    ear_tally t;
    int top = ear_weights(c, e, &q, &t);
    if (top < 0) return 0;
    double f = freedom / 65536.0, p = 0;
    int floor = freedom >= 65536u || top < 1 ? 0 : 1;
    for (int o = top; o >= floor; o--) {
        double po = o == floor ? pow(f, top - o) : pow(f, top - o) * (1 - f);
        uint32_t wx = 0;
        for (int j = 0; j < c->n; j++)
            if (ear_sym(c, j) == x && ear_match(c, e, j) >= o) wx += 64;
        p += po * wx / t.tot[o];
    }
    return p;
}
static double bits(double p) { return -log2(0.99 * p + 0.01 / 128.0); }   /* (a small escape for notes never played) */

/* how many of the n-grams of a are in b (both loops) */
static double ngram_share(const uint8_t *a, int na, const uint8_t *b, int nb, int g)
{
    int in = 0;
    for (int i = 0; i + g <= na; i++) {
        int found = 0;
        for (int j = 0; j < nb && !found; j++) {
            int k = 0;
            while (k < g && a[i + k] == b[(j + k) % nb]) k++;
            found = k == g;
        }
        in += found;
    }
    return (double)in / (na - g + 1);
}

/* a line played on from a take by the ear, as a looper's creature would: `amount` of the notes are the ear's */
static int avoid_on = 1;
static int improvise_on(ear_hist *ep, const uint8_t *take, int n, uint32_t freedom, uint32_t amount, uint32_t var, uint8_t *out);
static int improvise(const uint8_t *take, int n, uint32_t freedom, uint32_t amount, uint32_t var, uint8_t *out)
{
    ear_corpus c = {take, 1, (uint16_t)n, 1};
    ear_hist e;
    ear_prime(&e, &c, 0);
    return improvise_on(&e, take, n, freedom, amount, var, out);
}
static int improvise_on(ear_hist *ep, const uint8_t *take, int n, uint32_t freedom, uint32_t amount, uint32_t var, uint8_t *out)
{
    ear_corpus c = {take, 1, (uint16_t)n, 1};
    ear_hist e = *ep;
    int changed = 0;
    for (int i = 0; i < n; i++) {
        uint8_t s = take[i];
        if (dice_hit(0x494D5052u, var, (uint32_t)i, amount)) {
            ear_ask q = {0x45415230u, var, (uint32_t)i, freedom, avoid_on ? take[i] : -1, NULL, NULL};
            int j = ear_pick(&c, &e, &q);
            if (j >= 0) s = take[j];
        }
        changed += s != take[i];
        out[i] = s;
        ear_hear(&e, s);
    }
    *ep = e;
    return changed;
}

/* where a hit was played against where this one falls: the same sixteenth of the bar counts 32 times as much */
static uint32_t dweigh(void *ctx, int j) { return FUNK[j].pos % 16 == *(int *)ctx ? 256u : 8u; }

static void test_ear(void)
{
    printf("EAR\n");
    ear_corpus ode = {ODE, 1, sizeof ODE, 1};
    ear_hist e;
    char buf[160];

    /* 1. prediction: trained on phrases 1 to 3, how well does it expect phrase 4? */
    int counts[128] = {0};
    for (unsigned i = 0; i < sizeof ODE; i++) counts[ODE[i]]++;
    double b0 = 0;
    for (unsigned i = 0; i < sizeof ODE4; i++) b0 += bits((double)counts[ODE4[i]] / sizeof ODE);
    b0 /= sizeof ODE4;
    double best = 99; int bestf = 0;
    for (int f10 = 0; f10 <= 9; f10++) {
        double b = 0;
        ear_prime(&e, &ode, 0);                /* (phrase 4 follows phrase 3, which ends the take) */
        for (unsigned i = 0; i < sizeof ODE4; i++) {
            b += bits(ear_prob(&ode, &e, (uint32_t)(f10 * 6554), ODE4[i]));
            ear_hear(&e, ODE4[i]);
        }
        b /= sizeof ODE4;
        if (b < best) { best = b; bestf = f10; }
        if (f10 == 3) {
            snprintf(buf, sizeof buf, "phrase 4 at freedom 0.3: %.2f bits a note, against %.2f knowing only how often each note came", b, b0);
            check(b < b0 - 1.0, buf);
        }
    }
    snprintf(buf, sizeof buf, "its best is at freedom 0.%d: %.2f bits a note (a guess among the tune's 6 notes is %.2f)", bestf, best, log2(6));
    check(best < log2(6) - 1.0, buf);

    /* 2. what it plays keeps the player's moves, and copies less as freedom rises */
    uint8_t out[512], line[47 * 8];
    double last4 = 2;
    avoid_on = 0;                               /* (the ear left to itself: what it plays, not what it changes) */
    for (int f4 = 0; f4 <= 4; f4++) {
        uint32_t fr = f4 == 4 ? 65536u : (uint32_t)f4 * 16384u;
        int n = 0;
        ear_corpus oc = {ODE, 1, sizeof ODE, 1};
        ear_prime(&e, &oc, 0);
        for (int v = 1; v <= 8; v++) { improvise_on(&e, ODE, sizeof ODE, fr, 65536u, (uint32_t)v, out); memcpy(line + n, out, sizeof ODE); n += sizeof ODE; }
        double s2 = ngram_share(line, n, ODE, sizeof ODE, 2), s4 = ngram_share(line, n, ODE, sizeof ODE, 4);
        snprintf(buf, sizeof buf, "freedom %.2f: %3.0f%% of its two-note steps and %3.0f%% of its four-note runs are the player's", fr / 65536.0, s2 * 100, s4 * 100);
        if (f4 == 0) check(s4 > 0.999, buf);
        else if (f4 <= 3) check(s2 > 0.999 && s4 <= last4 + 0.02, buf);
        else check(s4 <= last4 + 0.02, buf);
        last4 = s4;
    }
    check(last4 < 0.75, "with no context at all, fewer than three in four of its four-note runs are copies");
    avoid_on = 1;

    /* 3. amount: how many notes the ear takes over */
    int ch = 0;
    for (int v = 1; v <= 20; v++) ch += improvise(ODE, sizeof ODE, 30000u, 16384u, (uint32_t)v, out);
    snprintf(buf, sizeof buf, "a quarter of the notes given to the ear: %.0f%% of the tune changes", 100.0 * ch / (20 * sizeof ODE));
    check(ch > 20 * (int)sizeof ODE * 15 / 100 && ch < 20 * (int)sizeof ODE * 30 / 100, buf);
    ch = 0;
    for (int v = 1; v <= 20; v++) ch += improvise(ODE, sizeof ODE, 30000u, 0, (uint32_t)v, out);
    check(ch == 0, "none given to the ear: the take, note for note");

    /* 4. the same asked twice is the same; another variation is another line */
    uint8_t a1[64], a2[64], b1[64];
    improvise(FRERE, sizeof FRERE, 30000u, 40000u, 7, a1);
    improvise(FRERE, sizeof FRERE, 30000u, 40000u, 7, a2);
    improvise(FRERE, sizeof FRERE, 30000u, 40000u, 8, b1);
    check(!memcmp(a1, a2, sizeof FRERE), "the same take, variation and dice: the same line");
    check(memcmp(a1, b1, sizeof FRERE) != 0, "the next variation: another line");

    /* 5. drums: every hit keeps its place in the bar, and the ear is told where it is */
    uint8_t dsym[NFUNK];
    for (int i = 0; i < NFUNK; i++) dsym[i] = FUNK[i].sym;
    ear_corpus dc = {dsym, 1, NFUNK, 1};
    int one = 0, one_k = 0, back = 0, back_s = 0, moved = 0;
    for (uint32_t v = 1; v <= 64; v++) {
        ear_prime(&e, &dc, 0);
        for (int i = 0; i < NFUNK; i++) {
            int pos = FUNK[i].pos % 16;
            ear_ask q = {0x44524D53u, v, (uint32_t)i, 32768u, -1, dweigh, &pos};
            int j = ear_pick(&dc, &e, &q);
            uint8_t s = j >= 0 ? dsym[j] : dsym[i];
            moved += s != dsym[i];
            if (FUNK[i].pos % 16 == 0 && dsym[i] == K) { one++; one_k += s == K; }
            if ((FUNK[i].pos % 16 == 4 || FUNK[i].pos % 16 == 12) && dsym[i] == S) { back++; back_s += s == S; }
            ear_hear(&e, s);
        }
    }
    snprintf(buf, sizeof buf, "drums at freedom 0.5: the kick stays on the one %.0f%% of the time, the snare on two and four %.0f%%, %.0f%% of hits change",
             100.0 * one_k / one, 100.0 * back_s / back, 100.0 * moved / (64 * NFUNK));
    check(one_k * 10 >= one * 9 && back_s * 10 >= back * 8 && moved > 0, buf);

    /* 6. avoid: a change is a change wherever the take has anything else to offer */
    int asked = 0, same = 0;
    ear_prime(&e, &ode, 0);
    for (int i = 0; i < (int)sizeof ODE; i++) {
        ear_ask q = {0x41564F44u, 3, (uint32_t)i, 40000u, ODE[i], NULL, NULL};
        int j = ear_pick(&ode, &e, &q);
        asked++; same += ODE[j] == ODE[i];
        ear_hear(&e, ODE[i]);
    }
    snprintf(buf, sizeof buf, "told to avoid the take's own note: it plays it anyway only %.0f%% of the time", 100.0 * same / asked);
    check(same * 4 < asked, buf);
}
static void test_harm(void)
{
    printf("HARMONY\n");
    char buf[160];
    int ok = 1;
    for (int t = 0; t < HARM_NTRIAD; t++) {
        for (int m = HARM_P; m <= HARM_R; m++) {
            int u = harm_move(t, m);
            int common = __builtin_popcount(harm_triad_pcs(t) & harm_triad_pcs(u));
            if (harm_move(u, m) != t || common != 2 || harm_vl(t, u) > 2) ok = 0;
        }
        for (int m = HARM_PL; m < HARM_NMOVE; m++) {
            int u = harm_move(t, m);
            if (harm_move(u, harm_inv(m)) != t || harm_vl(t, u) > 3) ok = 0;
        }
    }
    check(ok, "P, L and R undo themselves, keep two notes and move one by a step; the two-move ones move at most three half steps");
    check(harm_L(harm_triad(0, 0)) == harm_triad(4, 1) && harm_R(harm_triad(0, 0)) == harm_triad(9, 1) &&
          harm_move(harm_triad(0, 0), HARM_PL) == harm_triad(8, 0) && harm_move(harm_triad(0, 0), HARM_LP) == harm_triad(4, 0) &&
          harm_move(harm_triad(0, 0), HARM_LR) == harm_triad(7, 0) && harm_move(harm_triad(0, 0), HARM_RL) == harm_triad(5, 0),
          "from C: L is Em, R is Am, PL is Ab, LP is E, LR is G, RL is F");

    const harm_style styles[2] = {HARM_GENTLE, HARM_STRANGE};
    int closes = 1, steps_ok = 1, jumps = 0, total = 0;
    for (int si = 0; si < 2; si++)
        for (int home = 0; home < HARM_NTRIAD; home++)
            for (int n = 1; n <= 16; n++)
                for (uint32_t v = 0; v < 20; v++) {
                    uint8_t w[32];
                    harm_walk(0x50524F47u, v, home, n, &styles[si], w);
                    if (w[0] != home) closes = 0;
                    for (int s = 0; s < n; s++) {
                        int a = w[s], b = w[(s + 1) % n], one = a == b;
                        for (int m = 0; m < HARM_NMOVE && !one; m++) one = styles[si].w[m] && harm_move(a, m) == b;
                        if (!one) { steps_ok = 0; if (s == n - 1) closes = 0; }
                        jumps += harm_vl(a, b) > 3;
                        total++;
                    }
                }
    check(closes, "every walk (24 homes, 1 to 16 chords, 20 dice each) starts at home and its last chord is one move from home");
    check(steps_ok && !jumps, "every change in every walk is one move of its style: no voice jumps");

    /* gentle walks keep near the key, strange ones leave it */
    uint16_t cmaj = 0xAB5;                      /* C D E F G A B */
    double in_key[2];
    int distinct[2];
    for (int si = 0; si < 2; si++) {
        int in = 0, all = 0;
        uint8_t seen[100][8]; int ns = 0;
        for (uint32_t v = 0; v < 100; v++) {
            uint8_t w[8];
            harm_walk(0x50524F47u, v, harm_triad(0, 0), 8, &styles[si], w);
            for (int s = 0; s < 8; s++) { in += (harm_triad_pcs(w[s]) & ~cmaj) == 0; all++; }
            int dup = 0;
            for (int k = 0; k < ns && !dup; k++) dup = !memcmp(seen[k], w, 8);
            if (!dup) memcpy(seen[ns++], w, 8);
        }
        in_key[si] = (double)in / all; distinct[si] = ns;
    }
    snprintf(buf, sizeof buf, "eight chords from C: gentle walks %.0f%% in C major, strange ones %.0f%%", in_key[0] * 100, in_key[1] * 100);
    check(in_key[0] > 0.7 && in_key[1] < in_key[0] - 0.2, buf);
    snprintf(buf, sizeof buf, "100 dice give %d different gentle walks and %d strange ones", distinct[0], distinct[1]);
    check(distinct[0] >= 20 && distinct[1] >= 80, buf);
    {
        uint8_t w[8];
        static const char *const NN[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
        for (int si = 0; si < 2; si++) {
            printf("        %s from C:", si ? "strange" : "gentle ");
            for (uint32_t v = 1; v <= 3; v++) {
                harm_walk(0x50524F47u, v, 0, 8, &styles[si], w);
                printf("  ");
                for (int s = 0; s < 8; s++) printf("%s%s ", NN[harm_root(w[s])], harm_minor(w[s]) ? "m" : "");
                printf("|");
            }
            printf("\n");
        }
    }

    int snap_ok = 1;
    for (int nt = 40; nt < 90; nt++) { int s = harm_snap(nt, cmaj); if (!harm_has(cmaj, s) || abs(s - nt) > 1) snap_ok = 0; }
    check(snap_ok, "snapped to C major, every note lands on the scale a half step away at most");
}

static void test_form(void)
{
    printf("FORM\n");
    char buf[160];
    int ok = 1;
    for (uint32_t b = 0; b < 64; b++) if (form_var(1, b, 0, 0, 4) != b) ok = 0;
    check(ok, "no deja vu, no return: every block a new variation, the first the take");
    ok = 1;
    for (uint32_t b = 0; b < 64; b++) if ((form_var(1, b, 4, 20000, 4) == 0) != (b % 4 == 0)) ok = 0;
    check(ok, "the take returns every fourth block, and only then");
    ok = 1;
    for (uint32_t b = 1; b < 64; b++) if (form_var(1, b, 0, 65536, 3) != form_var(1, b > 3 ? b - 3 : b, 0, 65536, 3) && b > 3) ok = 0;
    check(ok, "full deja vu: the same three variations round and round");
    int again = 0, n = 0;
    for (uint32_t b = 8; b < 4008; b++) {
        uint32_t v = form_var(9, b, 0, 32768, 4);
        int seen = 0;
        for (uint32_t k = 1; k <= 4; k++) seen |= form_var(9, b - k, 0, 32768, 4) == v;
        again += seen; n++;
    }
    snprintf(buf, sizeof buf, "half deja vu: %.0f%% of blocks play a variation heard in the four before", 100.0 * again / n);
    check(again * 100 > n * 40 && again * 100 < n * 60, buf);
}

static void test_cost(void)
{
    printf("COST\n");
    static uint8_t big[512];
    for (int i = 0; i < 512; i++) big[i] = (uint8_t)(48 + (dice_u16(5, 0, (uint32_t)i) % 24));
    ear_corpus c = {big, 1, 512, 1};
    ear_hist e;
    ear_prime(&e, &c, 0);
    int found = 0;
    for (int i = 0; i < 2000; i++) {
        ear_ask q = {1, 1, (uint32_t)i, 30000u, -1, NULL, NULL};
        found += ear_pick(&c, &e, &q) >= 0;
    }
    check(found == 2000, "a 512-note take: 2000 picks, each finds a note (two passes of 512 places each)");
}

int main(void)
{
    test_ear();
    test_harm();
    test_form();
    test_cost();
    printf("%d of %d checks pass\n", checks - fails, checks);
    return fails != 0;
}
