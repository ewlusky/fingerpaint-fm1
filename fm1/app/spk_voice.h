/* spk_voice.h - a voice for the M-VAVE FM-1's built-in speaker. One header, no platform calls, no libm: copy it.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 * The speaker, measured on a real FM-1 (10/11 Dec 2026: a RODE NT1 15 cm in front of it, the jack empty, against the
 * FM-1's own USB audio; data and fit in the project's fm1-review-12-10/speaker/): it plays the LEFT channel only. It
 * plays nothing useful under about 280 Hz (-22 dB at 300 Hz, -8 at 400), is level from about 450 Hz with a bump of
 * +9 dB at 560-700 Hz, and falls over 8 kHz. Nothing limits it after MASTER.
 *
 * So, with the jack empty, fold the sound to mono and give it this voice (mono in, mono out, about -1..1, in place,
 * at the FM-1's 44,117.647 Hz):
 *   1. a 4th-order Butterworth high-pass at 270 Hz: what the speaker cannot play only used up the headroom;
 *   2. -5 dB at 590 Hz (Q 2): half of the bump (all of it would cost level where the speaker is strongest);
 *   3. +7 dB (SV_MAKEUP), times the caller's trim (trim_t, linear: the part that plays, say), glided over 10 ms;
 *   4. a limiter that looks 64 samples (1.45 ms) ahead: the gain is set for each piece of 32 samples, never above
 *      what that piece and the next one need, and ramps in between, so no sample goes over the ceiling and none is
 *      clipped; it lets go with an 80 ms time constant. The ceiling is SV_CEIL unless the caller sets its own
 *      (ceiling): the voice runs before MASTER, so SV_CEIL times full volume's gain over the volume's gain now limits
 *      only what would clip at the output, and leaves the sound alone at every volume short of the top.
 * Three biquads and a few compares a sample, one division every 32. The sound comes out 64 samples late.
 *
 *     spk_voice_t v;  spk_voice_init(&v);            (again whenever it was left unused: its state is stale)
 *     v.trim_t = 1.0f;                               (any time; it glides)
 *     v.ceiling = SV_CEIL * full_gain / gain;        (any time; SV_CEIL until then)
 *     spk_voice_block(&v, mono, n);
 */
#pragma once
#include <stdint.h>

#define SV_CH 32                          /* samples a piece */
#define SV_LOOK (2 * SV_CH)               /* the look-ahead: the piece going out and the next one */
#define SV_CEIL 0.89f                     /* -1 dB */
#define SV_MAKEUP 2.2387211f              /* +7 dB */
#define SV_REL 0.0090257f                 /* the limiter letting go, a piece: 80 ms */
#define SV_TRIM 0.0022641f                /* the trim's glide, a sample: 10 ms */

/* b0, b1, b2, a1, a2 at 44,117.647 Hz (RBJ): high-pass 270 Hz Q 0.5412 and Q 1.3066 (Butterworth, 4th order),
 * peaking 590 Hz -5 dB Q 2 */
static const float SV_BQ[3][5] = {
    { 0.965344000f, -1.930688000f, 0.965344000f, -1.929974125f, 0.931401874f },
    { 0.985137306f, -1.970274611f, 0.985137306f, -1.969546100f, 0.971003123f },
    { 0.988087601f, -1.938698722f, 0.957475462f, -1.938698722f, 0.945563063f },
};

typedef struct {
    float z[3][2];                        /* the biquads (transposed direct form II) */
    float buf[SV_LOOK];                   /* the look-ahead */
    int w, c;                             /* where the next sample goes; samples into the piece coming in */
    float pk;                             /* that piece's peak so far */
    float need;                           /* the gain the piece now going out needs */
    float g, step, goal;                  /* the gain, its ramp a sample and where the ramp ends */
    float trim, trim_t;                   /* the caller's trim (linear) and where it glides to */
    float ceiling;                        /* no sample goes over it (SV_CEIL, or the caller's) */
    float dn;                             /* +-1e-15 at the Nyquist rate, under everything: no filter state decays
                                           * into denormal numbers in silence (slow on some FPUs) */
} spk_voice_t;

static inline void spk_voice_init(spk_voice_t *v)
{
    int i;
    for (i = 0; i < 3; i++)
        v->z[i][0] = v->z[i][1] = 0.0f;
    for (i = 0; i < SV_LOOK; i++)
        v->buf[i] = 0.0f;
    v->w = v->c = 0;
    v->pk = 0.0f;
    v->need = v->g = v->goal = 1.0f;
    v->step = 0.0f;
    v->trim = v->trim_t = 1.0f;
    v->ceiling = SV_CEIL;
    v->dn = 1e-15f;
}

static inline float sv_bq(float *z, const float *k, float x)
{
    float y = k[0] * x + z[0];
    z[0] = k[1] * x - k[3] * y + z[1];
    z[1] = k[2] * x - k[4] * y;
    return y;
}

static inline void spk_voice_block(spk_voice_t *v, float *x, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        float s, out, a;
        v->trim += (v->trim_t - v->trim) * SV_TRIM;
        v->dn = -v->dn;
        s = sv_bq(v->z[0], SV_BQ[0], x[i] + v->dn);
        s = sv_bq(v->z[1], SV_BQ[1], s);
        s = sv_bq(v->z[2], SV_BQ[2], s) * (SV_MAKEUP * v->trim);
        out = v->buf[v->w] * v->g;        /* the sample that came in SV_LOOK samples ago */
        v->g += v->step;
        v->buf[v->w] = s;
        if (++v->w == SV_LOOK)
            v->w = 0;
        a = s < 0.0f ? -s : s;
        if (a > v->pk)
            v->pk = a;
        if (++v->c == SV_CH) {            /* a piece is in: the one before it goes out next, ramped to a gain that */
            float need = v->pk > v->ceiling ? v->ceiling / v->pk : 1.0f;   /* suits it and this one */
            float goal = v->goal + SV_REL * (1.0f - v->goal);
            if (goal > v->need)
                goal = v->need;
            if (goal > need)
                goal = need;
            v->g = v->goal;               /* (the ramp just ended there; no drift) */
            v->step = (goal - v->g) * (1.0f / (float)SV_CH);
            v->goal = goal;
            v->need = need;
            v->c = 0;
            v->pk = 0.0f;
        }
        x[i] = out;
    }
}
