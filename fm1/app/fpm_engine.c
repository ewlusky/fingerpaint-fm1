/* FINGERPAINT for the FM-1 – the sound engine: the voices (seven kinds of sound that answer to strike, glide, slide,
 * press and lift), the looper (it keeps what the fingers did, not the audio: every layer can still change its sound),
 * the fields (painted notes that are played on by dice), the sends and the punch-in effects.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * The same instrument as the VIBE FM firmware, cut to the FM-1: 8 voices, single-precision maths only (no `double`,
 * no maths library, no 64-bit integers), delay memory in 16 bits, echo and room at half the sample rate, and a block
 * in three steps so that two cores can share the voices:
 *
 *   fp_block_begin   one core   commands and loop events become a short list of what each voice does, and when
 *   fp_block_voices  any core   a voice works through its list and sounds into its core's bus
 *   fp_block_end     one core   both busses, the sends, the punch-in effects, the output
 *
 * Between the steps nothing runs beside them, so no value here needs a lock. */
#include "fpm_engine.h"
#include "db_dice.h"
#include "db_ear.h"
#include "fpm_wt.h"

void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);

volatile uint32_t fp_fx_mask;
volatile float    fp_fx_live = -1.0f;
volatile int32_t  fp_sel;
volatile int32_t  fp_voice_limit = FP_VOICES;
fp_state_t fp_st;
fp_params  fp_prm;

/* big tables can be given a section of their own by the app (the pool) */
#ifndef FP_BIG
#define FP_BIG
#endif

/* ================================================================ maths ========================================= */
typedef union { float f; uint32_t u; } fbits;
static float SR, ISR;
static float SIN[1026];                                /* (one more: a phase a hair under 0 lands on 1.0) */
static inline float fsin(float ph)                         /* ph in turns, any value */
{
  ph -= (float)(int)ph; if (ph < 0) ph += 1.0f;
  if (ph >= 1.0f) ph = 0.0f;                               /* -1e-9 + 1 rounds to 1.0: SIN[i + 1] would be SIN[1025] */
  float x = ph * 1024.0f; int i = (int)x;
  return SIN[i] + (SIN[i + 1] - SIN[i]) * (x - (float)i);
}
/* 2^x: the nearest whole number by the exponent, the rest (-0.5 to 0.5) by a series. Where x is small it has to be
   right to a millionth: a one-pole's factor is 2^x just under 0, and an error of a ten-thousandth there (a series
   run from 0 to 1 has it at 1) ends every decay and release within a quarter of a second, whatever was asked. */
static float f_exp2(float x)
{
  if (x < -100.0f) return 0.0f;
  if (x > 100.0f) x = 100.0f;
  int i = (int)(x + 100.5f) - 100;
  float f = x - (float)i;
  float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * (0.00133336f + f * 0.00015404f)))));
  fbits b; b.u = (uint32_t)(i + 127) << 23;
  return p * b.f;
}
static inline float f_mtof(float n) { return 8.1757989f * f_exp2(n * (1.0f / 12.0f)); }                 /* note -> Hz */
static inline float f_coef(float s, float rate) { return s <= 0 ? 0.0f : f_exp2(-1.442695f / (s * rate)); }  /* 1/e in s */
static inline float f_abs(float v) { return v < 0 ? -v : v; }
static inline float f_clamp(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float f_tanh(float x) { if (x > 3) return 1; if (x < -3) return -1; float x2 = x * x; return x * (27.0f + x2) / (27.0f + 9.0f * x2); }
static float f_sqrt(float x)                         /* (no maths library: a guess from the bits, then Newton twice) */
{
  if (x <= 0) return 0;
  union { float f; uint32_t u; } c = { x };
  c.u = (c.u >> 1) + 0x1FC00000u;
  float y = c.f;
  y = 0.5f * (y + x / y); y = 0.5f * (y + x / y);
  return y;
}
/* FEEL: a strike's level, -R (1 - sqrt strike) dB. The pad's light touches come at strikes of 10 to 40: at 20 of 127
   SOFT is 7 dB under the hardest, MEDIUM 11, FIRM 17 (0.9's law, strike x (0.35 + 0.65 strike), put it 21 dB under) */
static float strike_gain(float v)
{
  static const float R[3] = { 12.0f, 18.0f, 28.0f };
  int f = fp_prm.feel; if (f < 0 || f > 2) f = 0;
  v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
  return f_exp2(-R[f] * (1.0f - f_sqrt(v)) * (1.0f / 6.0206f));
}
static inline float snap0(float x) { return (x < 1e-9f && x > -1e-9f) ? 0.0f : x; }        /* nothing lingers near zero */
static inline float noise(uint32_t *s) { uint32_t x = *s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; *s = x; return (float)(int32_t)x * (1.0f / 2147483648.0f); }
static inline float pblep(float t, float dt)
{
  if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
  if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
  return 0.0f;
}
static inline int16_t q16(float x, float scale)            /* into 16 bits, rounded, never past the ends */
{
  x *= scale;
  if (x > 32766.0f) x = 32766.0f; if (x < -32766.0f) x = -32766.0f;
  return (int16_t)((int)(x + 32768.5f) - 32768);
}

/* the filter: a state-variable one in its trapezoidal form (low, band and high from one step) */
typedef struct { float ic1, ic2; } svf;
typedef struct { float k, a1, a2, a3; } svfc;
static void svf_set(svfc *c, float fc, float q)
{
  fc = f_clamp(fc, 10.0f, SR * 0.45f);
  float ph = fc * ISR * 0.5f;                              /* tan(pi fc / sr) as sin / cos */
  float g = fsin(ph) / fsin(ph + 0.25f);
  c->k = 1.0f / (q < 0.3f ? 0.3f : q);
  c->a1 = 1.0f / (1.0f + g * (g + c->k)); c->a2 = g * c->a1; c->a3 = g * c->a2;
}
#define SVF_STEP(i1, i2, c, in, v1, v2) do { float v3_ = (in) - i2; v1 = (c).a1 * i1 + (c).a2 * v3_; v2 = i2 + (c).a2 * i1 + (c).a3 * v3_; \
  i1 = 2.0f * v1 - i1; i2 = 2.0f * v2 - i2; } while (0)

/* ================================================================ the sounds ===================================== */
enum { K_VA, K_FM, K_STR, K_DRUM, K_WT, K_SWARM, K_GEN, K_SMP };   /* (K_SMP: a pack's samples, the VIBE only) */
typedef struct {
  const char *name; int kind, cat, mono;
  float shape, pw, mix2, tune2, det, sub, noise;     /* the source (what each means: see the kind's render) */
  float cut, res, ktrk, fenv, fdec;                  /* the filter: cutoff as a note number, its envelope in semitones */
  float atk, dec, sus, rel;
  float pamp, pcut, pvib, pmod;                      /* PRESS -> level (0..1), cutoff (st), vibrato (st), timbre */
  float scut, smod;                                  /* SLIDE -> cutoff (st), timbre (both ways from where the finger landed) */
  float vcut;                                        /* STRIKE -> cutoff (st) */
  float vibd, vibdly, porta;                         /* a vibrato that comes by itself after a while; mono glide (s) */
  float cho, dly, rev, gain;
} fp_sound;

/* The three kinds that are the FM-1 edition's own:
     K_WT     a wavetable (fpm_wt.h). pw: the table; shape: the wave it rests on, 0..1 through the eight; fenv, fdec: how
              far the start of a note throws it up the table, and how fast it falls back; mix2, tune2, det: a second one
              beside it. PRESS and SLIDE (pmod, smod) move through the table.
     K_SWARM  five sawtooths that pull on each other (Kuramoto's oscillators, as Vald Labs' Kurare plays them). det: how
              far apart they are tuned, in cents; mix2: how hard they pull when nothing is pressed; PRESS (pmod) pulls
              them into one voice, SLIDE (smod) spreads them.
     K_GEN    a wave of twelve points, each of which wanders a little every time it comes round (Xenakis' GENDYN, in
              small). shape: how far a point jumps; pw: how far its place in time may move, which is the pitch's own
              unrest; PRESS (pmod) makes it rougher, SLIDE (smod) wilder. Let go, it finds its way back to a sine. */
static const fp_sound SOUNDS[FP_SOUNDS] = {
  /* name          kind    cat        mono  shape  pw    mix2  tune2 det   sub   noise  cut  res   ktrk  fenv fdec   atk    dec   sus   rel    pamp pcut pvib  pmod   scut smod   vcut  vibd vibdly porta  cho   dly   rev   gain */
  { "GLASS KEYS", K_FM, CAT_KEYS, 0, 0.28f, 0.0f, 0.5f, 14.0f, 4, 0.0f, 0.0f, 110, 0.0f, 0.3f, 1.1f, 0.22f, 0.002f, 1.6f, 0.0f, 0.5f, 0.0f, 0, 0.25f, 0.6f, 0, 2.0f, 0, 0.0f, 0.0f, 0, 0.35f, 0.15f, 0.35f, 1.15f },
  { "NYLON", K_STR, CAT_KEYS, 0, 0.55f, 0.35f, 0.0f, 0.0f, 0, 0.0f, 1.0f, 112, 0.0f, 0.5f, 0, 0.2f, 0.001f, 0.3f, 0.45f, 0.25f, 0.0f, 10, 0.2f, 0.0f, 20, 0.6f, 18, 0.0f, 0.0f, 0, 0.1f, 0.1f, 0.3f, 1.1f },
  { "MALLETS", K_FM, CAT_KEYS, 0, 2.4f, 0.0f, 0.0f, 3.5f, 0, 0.25f, 0.0f, 120, 0.0f, 0.2f, 3.0f, 0.12f, 0.001f, 0.7f, 0.0f, 0.4f, 0.0f, 0, 0.0f, 0.5f, 0, 2.1f, 0, 0.0f, 0.0f, 0, 0.1f, 0.25f, 0.4f, 0.9f },
  { "SQUEEZEBOX", K_VA, CAT_KEYS, 0, 0.5f, 0.5f, 0.5f, 12.0f, 3, 0.5f, 0.0f, 96, 0.1f, 0.4f, 0, 0.2f, 0.01f, 0.2f, 1.0f, 0.12f, 0.75f, 24, 0.0f, 0.0f, 28, 0.3f, 0, 0.0f, 0.0f, 0, 0.6f, 0.0f, 0.3f, 0.3f },
  { "DRAWBARS", K_WT, CAT_KEYS, 0, 0.3f, FPW_BARS, 0.0f, 0.0f, 0, 0.0f, 0.0f, 124, 0.0f, 0.2f, 0.25f, 0.08f, 0.004f, 0.3f, 1.0f, 0.08f, 0.3f, 0, 0.15f, 0.6f, 0, 0.8f, 0, 0.0f, 0.0f, 0, 0.5f, 0.05f, 0.3f, 0.5f },
  { "CHIP KEYS", K_WT, CAT_KEYS, 0, 0.143f, FPW_CHIP, 0.0f, 0.0f, 0, 0.0f, 0.0f, 130, 0.0f, 0.1f, 0.0f, 0.2f, 0.001f, 0.25f, 0.6f, 0.06f, 0.2f, 0, 0.3f, 0.3f, 0, 0.8f, 0, 0.25f, 0.25f, 0, 0.0f, 0.3f, 0.1f, 0.8f },
  { "GLASS HARP", K_WT, CAT_KEYS, 0, 0.15f, FPW_GLASS, 0.4f, 0.0f, 6, 0.0f, 0.0f, 124, 0.0f, 0.2f, 0.5f, 0.5f, 0.01f, 2.5f, 0.25f, 1.2f, 0.4f, 0, 0.1f, 0.7f, 0, 0.5f, 0, 0.0f, 0.0f, 0, 0.4f, 0.3f, 0.6f, 0.8f },
  { "SUB PRESS", K_VA, CAT_BASS, 1, 0.0f, 0.5f, 0.0f, 0.0f, 0, 0.9f, 0.0f, 62, 0.25f, 0.3f, 14, 0.18f, 0.003f, 0.3f, 0.85f, 0.12f, 0.0f, 40, 0.0f, 0.0f, 24, 0.0f, 10, 0.0f, 0.0f, 0.05f, 0.0f, 0.0f, 0.05f, 0.5f },
  { "ACID SLIDE",  K_VA,   CAT_BASS,  1,    0.15f, 0.5f, 0.0f, 0.0f,  0,   0.0f, 0.0f,  70,  0.78f, 0.2f, 30,  0.16f, 0.002f, 0.25f, 0.6f, 0.08f, 0.0f, 20, 0.0f,  0.0f,  36,  0.3f,  14,   0.0f, 0.0f, 0.07f, 0.0f,  0.2f,  0.1f,  0.6f },
  { "FM BASS", K_FM, CAT_BASS, 0, 2.2f, 0.25f, 0.0f, 1.0f, 0, 0.4f, 0.0f, 110, 0.0f, 0.2f, 3.5f, 0.1f, 0.002f, 0.35f, 0.55f, 0.1f, 0.0f, 0, 0.0f, 0.8f, 0, 2.3f, 0, 0.0f, 0.0f, 0, 0.0f, 0.0f, 0.05f, 0.65f },
  { "RUBBER BASS", K_STR, CAT_BASS, 0, 0.35f, 0.6f, 0.0f, 0.0f, 0, 0.3f, 1.0f, 100, 0.1f, 0.4f, 0, 0.2f, 0.001f, 0.3f, 0.3f, 0.15f, 0.0f, 12, 0.15f, 0.0f, 18, 0.55f, 12, 0.0f, 0.0f, 0, 0.0f, 0.0f, 0.08f, 1.2f },
  { "GROWL BASS", K_WT, CAT_BASS, 1, 0.1f, FPW_GROWL, 0.0f, 0.0f, 0, 0.6f, 0.0f, 86, 0.15f, 0.3f, 0.35f, 0.18f, 0.003f, 0.3f, 0.85f, 0.1f, 0.1f, 14, 0.0f, 0.8f, 38, 0.6f, 10, 0.0f, 0.0f, 0.06f, 0.0f, 0.0f, 0.05f, 0.6f },
  { "SAW HERO",    K_VA,   CAT_LEAD,  0,    0.0f,  0.5f, 0.6f, 0.0f,  9,   0.0f, 0.0f,  92,  0.3f, 0.5f, 12,   0.3f, 0.004f, 0.4f, 0.8f, 0.2f,  0.2f, 18, 0.4f,  0.0f,  30,  0.0f,  10,   0.3f, 0.35f, 0,     0.3f,  0.3f,  0.3f,  0.5f },
  { "PULSE HERO", K_VA, CAT_LEAD, 1, 0.6f, 0.5f, 0.0f, 0.0f, 0, 0.0f, 0.0f, 104, 0.1f, 0.5f, 0, 0.2f, 0.002f, 0.2f, 0.9f, 0.08f, 0.0f, 8, 0.5f, 0.0f, 28, 0.4f, 0, 0.35f, 0.3f, 0.04f, 0.1f, 0.35f, 0.2f, 0.38f },
  { "BREATH", K_VA, CAT_LEAD, 0, 0.5f, 0.5f, 0.0f, 0.0f, 0, 0.6f, 0.22f, 84, 0.05f, 0.8f, 0, 0.2f, 0.03f, 0.2f, 1.0f, 0.15f, 1.0f, 26, 0.25f, 0.0f, 26, 0.25f, 0, 0.12f, 0.5f, 0, 0.15f, 0.2f, 0.45f, 0.36f },
  { "BOWED", K_STR, CAT_LEAD, 0, 0.14f, 0.3f, 0.5f, 0.0f, 0, 0.0f, 0.3f, 98, 0.15f, 0.5f, 0, 0.2f, 0.04f, 0.3f, 1.0f, 0.2f, 0.35f, 14, 0.3f, 1.0f, 24, 0.6f, 0, 0.1f, 0.6f, 0, 0.2f, 0.15f, 0.45f, 1.2f },
  { "SYNC HERO", K_WT, CAT_LEAD, 0, 0.12f, FPW_SYNC, 0.35f, 0.0f, 7, 0.0f, 0.0f, 118, 0.1f, 0.3f, 0.3f, 0.25f, 0.003f, 0.4f, 0.85f, 0.18f, 0.2f, 6, 0.3f, 0.75f, 0, 0.9f, 0, 0.2f, 0.4f, 0, 0.2f, 0.3f, 0.25f, 0.63f },
  { "SWARM", K_SWARM, CAT_LEAD, 0, 0.0f, 0.0f, 0.05f, 0.0f, 28, 0.2f, 0.0f, 92, 0.15f, 0.4f, 10, 0.3f, 0.004f, 0.4f, 0.9f, 0.25f, 0.25f, 14, 0.0f, 0.65f, 40, 0.8f, 0, 0.0f, 0.0f, 0, 0.2f, 0.25f, 0.3f, 0.6f },
  { "CHAOS", K_GEN, CAT_LEAD, 0, 0.03f, 0.0f, 0.0f, 0.0f, 0, 0.15f, 0.0f, 90, 0.2f, 0.4f, 8, 0.25f, 0.004f, 0.4f, 0.9f, 0.2f, 0.3f, 16, 0.0f, 0.5f, 44, 0.8f, 0, 0.0f, 0.0f, 0, 0.15f, 0.3f, 0.3f, 0.6f },
  { "SWELL PAD", K_VA, CAT_PAD, 0, 0.0f, 0.5f, 0.9f, 0.0f, 14, 0.2f, 0.0f, 78, 0.1f, 0.3f, 0, 0.5f, 0.35f, 0.6f, 0.9f, 1.2f, 0.5f, 30, 0.0f, 0.0f, 24, 0.0f, 0, 0.0f, 0.0f, 0, 0.7f, 0.25f, 0.6f, 0.44f },
  { "TAPE STRINGS", K_VA, CAT_PAD, 0, 0.2f, 0.5f, 0.8f, 12.0f, 11, 0.0f, 0.02f, 90, 0.0f, 0.4f, 0, 0.5f, 0.18f, 0.5f, 0.85f, 0.7f, 0.3f, 18, 0.3f, 0.0f, 30, 0.2f, 0, 0.12f, 0.4f, 0, 0.8f, 0.1f, 0.5f, 0.38f },
  { "CHOIR GLASS", K_FM, CAT_PAD, 0, 0.7f, 0.1f, 0.8f, 2.0f, 7, 0.0f, 0.0f, 108, 0.0f, 0.3f, 0.6f, 1.2f, 0.25f, 0.8f, 0.85f, 1.4f, 0.6f, 0, 0.2f, 1.4f, 0, 2.1f, 0, 0.0f, 0.0f, 0, 0.6f, 0.3f, 0.7f, 0.48f },
  { "SHIMMER", K_FM, CAT_PAD, 0, 0.6f, 0.0f, 0.7f, 7.0f, 10, 0.0f, 0.0f, 124, 0.0f, 0.2f, 1.6f, 1.5f, 0.02f, 2.5f, 0.3f, 2.0f, 0.3f, 0, 0.15f, 1.0f, 0, 2.4f, 0, 0.0f, 0.0f, 0, 0.5f, 0.45f, 0.8f, 0.46f },
  { "DRONE", K_STR, CAT_PAD, 0, 0.2f, 0.45f, 0.35f, 0.0f, 0, 0.3f, 0.2f, 96, 0.2f, 0.4f, 0, 0.2f, 0.3f, 0.5f, 1.0f, 1.5f, 0.25f, 20, 0.0f, 0.8f, 26, 0.4f, 0, 0.0f, 0.0f, 0, 0.4f, 0.2f, 0.7f, 1.0f },
  { "VOWELS", K_WT, CAT_PAD, 0, 0.25f, FPW_VOWELS, 0.7f, 0.0f, 9, 0.0f, 0.0f, 110, 0.0f, 0.3f, 0.0f, 0.3f, 0.25f, 0.6f, 0.9f, 0.9f, 0.5f, 8, 0.2f, 0.6f, 0, 0.6f, 0, 0.0f, 0.0f, 0, 0.6f, 0.2f, 0.6f, 0.52f },
  { "HIVE", K_SWARM, CAT_PAD, 0, 0.0f, 0.0f, 0.0f, 0.0f, 45, 0.3f, 0.02f, 86, 0.1f, 0.3f, 0, 0.3f, 0.3f, 0.6f, 0.95f, 1.2f, 0.4f, 22, 0.0f, 0.6f, 26, 0.9f, 0, 0.0f, 0.0f, 0, 0.5f, 0.2f, 0.6f, 0.58f },
  { "EMBERS", K_GEN, CAT_PAD, 0, 0.06f, 0.15f, 0.0f, 0.0f, 0, 0.35f, 0.0f, 86, 0.1f, 0.3f, 0, 0.3f, 0.4f, 0.8f, 0.95f, 1.5f, 0.4f, 20, 0.0f, 0.35f, 46, 0.6f, 0, 0.0f, 0.0f, 0, 0.5f, 0.3f, 0.7f, 0.44f },
  { "KIT 808", K_DRUM, CAT_DRUMS, 0, 0, 0, 0, 0, 0, 0, 0, 130, 0, 0, 0, 0.1f, 0.001f, 0.1f, 0, 0.1f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0f, 0.05f, 0.12f, 0.8f },
  { "KIT TIGHT", K_DRUM, CAT_DRUMS, 0, 1, 0, 0, 0, 0, 0, 0, 130, 0, 0, 0, 0.1f, 0.001f, 0.1f, 0, 0.1f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0f, 0.0f, 0.18f, 0.8f },
  { "KIT GLITCH", K_DRUM, CAT_DRUMS, 0, 2, 0, 0, 0, 0, 0, 0, 130, 0, 0, 0, 0.1f, 0.001f, 0.1f, 0, 0.1f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0f, 0.2f, 0.15f, 0.78f },
};
const char *const FP_CAT_NAME[CAT_COUNT] = { "DRUMS", "BASS", "KEYS", "LEAD", "PAD" };
#ifdef FP_HOST
/* a pack's sounds (the VIBE): made by fp_pack_ready from what the loader read (fp_pack.c), a slot each */
fp_pack_info fp_pk[FP_PACKS];
const int16_t *fp_pk_pcm;
volatile uint32_t fp_pk_gen[FP_PACKS], fp_pk_ack[FP_PACKS];
static fp_sound PKS[FP_PACKS] = {
    /* (not the table of the thirty: the bench counts those) */ { "PACK 1", K_SMP, CAT_KEYS, 0 }, { "PACK 2", K_SMP, CAT_KEYS, 0 },
    { "PACK 3", K_SMP, CAT_KEYS, 0 }, { "PACK 4", K_SMP, CAT_KEYS, 0 } };
static inline const fp_sound *SND(int s) { return s >= FP_SOUNDS ? &PKS[s - FP_SOUNDS] : &SOUNDS[s]; }
static inline int is_kit(const fp_sound *s) { return s->kind == K_DRUM || (s->kind == K_SMP && s->cat == CAT_DRUMS); }
void fp_pack_ready(int k, uint32_t gen)
{
  if (k < 0 || k >= FP_PACKS) return;
  const fp_pack_info *i = &fp_pk[k]; fp_sound *s = &PKS[k];
  memset(s, 0, sizeof *s);
  s->name = i->name; s->kind = K_SMP; s->cat = i->drums ? CAT_DRUMS : (i->cat >= 0 && i->cat < CAT_COUNT ? i->cat : CAT_KEYS);
  s->cut = i->cut > 0 ? i->cut : 132; s->res = i->res; s->atk = i->atk > 0.0005f ? i->atk : 0.0005f; s->dec = 1.0f; s->sus = 1.0f;
  s->rel = i->rel > 0.004f ? i->rel : 0.25f;
  s->pamp = i->pamp; s->pcut = i->pcut; s->scut = i->scut; s->vcut = i->vcut; s->pvib = i->pvib;
  s->dly = 0.15f; s->rev = 0.3f; s->gain = i->gain > 0 ? i->gain : 1.0f;
  __atomic_thread_fence(__ATOMIC_RELEASE);          /* (the sound and its samples before the generation that lets voices at them) */
  fp_pk_gen[k] = gen ? gen : 1u;
}
#else
#define FP_NSND FP_SOUNDS
#define SND(s) (&SOUNDS[(s)])
#define is_kit(s) ((s)->kind == K_DRUM)
#endif
static inline int snd(int s) { return s < 0 ? 0 : s >= FP_NSND ? FP_NSND - 1 : s; }
const char *fp_sound_name(int s) { return SND(snd(s))->name; }
int fp_sound_cat(int s) { return SND(snd(s))->cat; }
int fp_sound_is_drums(int s) { return is_kit(SND(snd(s))); }
/* a bass sits an octave under what is played: the pad's grid starts at C3, the keys too (a pack's sound: where its
   samples lie) */
int fp_sound_oct(int s)
{
#ifdef FP_HOST
  if (snd(s) >= FP_SOUNDS) return fp_pk[snd(s) - FP_SOUNDS].shift;
#endif
  return fp_sound_cat(s) == CAT_BASS ? -12 : 0;
}

/* the drums of a kit: sixteen, a note each (from C1 = 36 up, and again every sixteen notes) */
typedef struct { const char *name; float f0, sweep, tsw, tdec, tone, nlev, nfreq, ndec; int metal, clap, hp; } drumdef;
static const drumdef DRUMS[16] = {
  { "KICK",     48,  3.2f, 0.035f, 0.55f, 1.0f, 0.04f, 3000, 0.02f, 0, 0, 0 },
  { "RIM",      430, 0.4f, 0.01f,  0.035f, 0.7f, 0.35f, 2500, 0.03f, 0, 0, 0 },
  { "SNARE",    185, 0.6f, 0.02f,  0.14f, 0.55f, 0.75f, 2400, 0.2f,  0, 0, 0 },
  { "CLAP",     0,   0,    0.01f,  0.01f, 0.0f, 1.0f,  1300, 0.25f, 0, 1, 0 },
  { "SNARE 2",  240, 0.4f, 0.015f, 0.09f, 0.5f, 0.85f, 3800, 0.13f, 0, 0, 1 },
  { "TOM LO",   95,  0.9f, 0.05f,  0.4f,  1.0f, 0.06f, 1500, 0.04f, 0, 0, 0 },
  { "HAT",      0,   0,    0.01f,  0.01f, 0.0f, 0.0f,  8000, 0.055f, 1, 0, 1 },
  { "TOM MID",  140, 0.9f, 0.05f,  0.33f, 1.0f, 0.06f, 1800, 0.04f, 0, 0, 0 },
  { "HAT 2",    0,   0,    0.01f,  0.01f, 0.0f, 0.2f,  9500, 0.025f, 1, 0, 1 },
  { "TOM HI",   200, 0.8f, 0.045f, 0.27f, 1.0f, 0.06f, 2200, 0.04f, 0, 0, 0 },
  { "OPEN HAT", 0,   0,    0.01f,  0.01f, 0.0f, 0.0f,  8000, 0.42f, 1, 0, 1 },
  { "CONGA",    310, 0.25f, 0.02f, 0.2f,  1.0f, 0.1f,  2000, 0.02f, 0, 0, 0 },
  { "COWBELL",  0,   0,    0.01f,  0.01f, 0.0f, 0.0f,  2600, 0.28f, 2, 0, 0 },
  { "CRASH",    0,   0,    0.01f,  0.01f, 0.0f, 0.5f,  6500, 1.3f,  1, 0, 1 },
  { "SHAKER",   0,   0,    0.01f,  0.01f, 0.0f, 1.0f,  7500, 0.07f, 0, 0, 1 },
  { "ZAP",      160, 14.0f, 0.045f, 0.22f, 0.9f, 0.0f, 3000, 0.02f, 0, 0, 0 },
};
/* each drum's level in the kit (12-11, measured on a BS.1770 meter: four hits at velocity 100, half a second apart,
   the three kits averaged, against the KICK): the CRASH was 7.9 LU over the kick, the SNARE 5.2 and the CLAP 7.6
   under it, the toms level with it. Trimmed to a drum machine's mix: KICK 0, SNARE -1.5, SNARE 2 -2, CLAP -2.5, toms
   -2 to -3, CONGA -4, ZAP -2, CRASH -4, OPEN HAT -6, RIM and COWBELL -7, HAT -9, SHAKER -9, HAT 2 -10 (each within
   about 1 LU of that after the trim). In dB: 0, +3.9, +4.2, +5.6, +2.3, -2.3, +3.5, -2.4, +5.0, -2.2, -1.3, -2.6, +1.2,
   -12.9, -1.2, -2.0 */
static const float DRUM_LVL[16] = { 1.000f, 1.567f, 1.622f, 1.905f, 1.303f, 0.767f, 1.496f, 0.759f, 1.778f, 0.776f, 0.861f,
                                    0.741f, 1.148f, 0.226f, 0.871f, 0.794f };
typedef struct { float pitch, decay, noise, sweep, crush; } kitdef;
static const kitdef KITS[3] = { { 1.0f, 1.0f, 1.0f, 1.0f, 0 }, { 1.4f, 0.55f, 1.25f, 0.7f, 0 }, { 0.75f, 0.7f, 1.0f, 2.6f, 1 } };
static int drum_of(int note) { int d = (note - 36) % 16; return d < 0 ? d + 16 : d; }
const char *fp_drum_name(int s, int note)
{
#ifdef FP_HOST
  if (snd(s) >= FP_SOUNDS) { const char *n = fp_pk[snd(s) - FP_SOUNDS].pad[drum_of(note)]; return n[0] ? n : DRUMS[drum_of(note)].name; }
#endif
  (void)s; return DRUMS[drum_of(note)].name;
}

/* ================================================================ the command rings ============================= */
#define QN 256                                             /* from the main loop */
static fp_cmd q[QN];
static volatile uint32_t qw, qr;
void fp_send(int cmd, int a, int b, int c, float v, float w)
{
  uint32_t wi = qw;
  if (wi - qr >= QN - 32 && cmd >= C_BEND && cmd <= C_GLOBAL) return;   /* nearly full: a move may be lost, a note never */
  if (wi - qr >= QN) return;
  fp_cmd *x = &q[wi % QN];
  x->cmd = (uint8_t)cmd; x->a = (uint8_t)a; x->b = (uint8_t)b; x->c = (uint8_t)c; x->v = v; x->w = w;
  qw = wi + 1;
}
#define AQN 192                                            /* from the audio interrupt itself: read in the same call */
static fp_cmd aq[AQN];
static int aqn;
void fp_send_audio(int cmd, int a, int b, int c, float v, float w)
{
  if (aqn >= AQN - 32 && cmd >= C_BEND && cmd <= C_GLOBAL) {            /* nearly full: the newest move of a kind wins */
    for (int i = aqn - 1; i >= 0; i--) if (aq[i].cmd == cmd && aq[i].a == a && (cmd != C_GLOBAL || aq[i].b == b)) { aq[i].v = v; return; }
    return;
  }
  if (aqn >= AQN) return;
  fp_cmd *x = &aq[aqn++];
  x->cmd = (uint8_t)cmd; x->a = (uint8_t)a; x->b = (uint8_t)b; x->c = (uint8_t)c; x->v = v; x->w = w;
}

/* ================================================================ the voices ==================================== */
#define OWN_LOOP 0x80000000u
#define OWN_FIELD 0x40000000u                        /* a field's note: | part << 8 | which of its two */
#define SWN 5                                        /* a swarm's sawtooths */
#define GENN 12                                      /* the points of a wave that wanders */
#define G_LIVE FP_TAKES                              /* the group of what is played now (a part's layers: 0..FP_TAKES-1) */
#ifndef FP_STRN
#define FP_STRN 2048                                 /* a string's line (16 bits a sample; a power of two) */
#endif
#define STRN FP_STRN
#define STRSC 16384.0f

/* what a voice is told to do in a block: a short list, in the order of the block's steps */
enum { OP_ON = 1, OP_RETRIG, OP_OFF, OP_KILL, OP_CHOKE, OP_BEND, OP_PRESS, OP_SLIDE, OP_GBEND, OP_GPRESS, OP_GSLIDE, OP_GOFF };
typedef struct { uint8_t sub, kind, a, pad; float v; } vop;
#define FP_OPS 16
typedef struct { uint8_t part, note, autop, loop, sound, g_on; uint32_t seed, lane; float vel, gb, gp, gs, from; } onrec;   /* from: the pitch it glides from */
#define FP_ONR 24
static onrec ONR[FP_ONR];
static int n_onr;

typedef struct {                                     /* what sounds: the voices' step alone reads and writes it */
  uint8_t on, gate, part, kind, autop, drum, loop, est, fresh, g_on, d_clap, note, choke;
  const fp_sound *s;
  float vel, lift;
  float bend_t, press_t, slide_t, bend, press, slide;   /* what the finger says, and smoothed */
  float gb, gp, gs;                                  /* what the pad says to every key of the voice's group */
  float note_cur;                                    /* the pitch it is on, gliding to its note */
  float gl;                                          /* GLIDE: semitones a second, to arrive in the knob's time (0: the sound's own glide) */
  float mt;                                          /* time since the note began (a mono note: since it was taken over): MOTION's vibrato and tremolo come after DELAY */
  float ph1, ph2, ph3, phs, fbz, dt, g;
  float env, a_inc, d_coef, r_coef, sus;
  float pbase;                                       /* the lightest the press has been since the note began (-1: not yet) */
  float fe;                                          /* the filter's envelope, 1 -> 0 */
  float vibph, t;
  svf f; uint32_t nz;
  float pan;
  /* string */
  int dw, exc_n; float dlp, exc_lp, exc_amp, dlen, dcx;
  /* drum */
  float d_t, d_ta, d_na, d_ph, d_mph[4], d_hold, roll; int d_cnt;
  /* a wavetable: where in its table it is; a swarm: its five; a wave that wanders: its points and where it is among them */
  float wpos, sw[SWN], ga[GENN], gd[GENN], gy0, gy1, ginv, gph; int gi;
  uint32_t dlane;                                    /* what plays by itself: the dice its DRIFT wanders by (0: a touch) */
#ifdef FP_HOST
  uint8_t pk, reg; uint32_t pkgen; int32_t spos; float sfr, sdc;   /* a pack's sample: its slot, region, generation; where it reads (frame,
                                                        fraction) and how fast */
#endif
} vrender;
typedef struct {
  /* what the first step knows of the voice (who holds it, what it was last told) */
  uint8_t c_on, c_gate, c_part, c_group, c_drum, c_loop, c_sound, c_autop, c_kind, nops;
  uint32_t c_owner, c_age;
  vop ops[FP_OPS];
  vrender r;
} voice;
static voice V[FP_VOICES];
static int16_t STR[FP_VOICES][STRN] FP_BIG;
static uint32_t vage;
static int vgen[FP_VOICES];
#ifdef FP_HOST                                       /* (the VIBE's MIDI OUT: a note lasts as long as its finger, also where
                                                        the sound died away first; the FM-1 has no MIDI out) */
uint32_t fp_held[FP_VOICES];                         /* a slot whose sound has ended while its finger is still down: its owner */
static void held_end(uint32_t own) { for (int i = 0; i < FP_VOICES; i++) if (fp_held[i] == own) fp_held[i] = 0; }
#endif
static int cur_sub;                                  /* the step of the block the first step is working out */

/* a block's copy of what the knobs say, a part each */
typedef struct {
  int sound; float tone, atk, rel, space, press, slide, glide; int oct; float level, pan; int mute;
  float dat;                                         /* ATTACK as a kit reads it: -0.5 (harder) .. 0.5 (softer), 0 in the middle */
  uint32_t dens, dp, seed; float drift; int hold, rate, stay;   /* DENSITY and DRIFT of 65536, the dice, a variation's stay, the field's step and paint */
  float porta, vib, vdly, trem;                      /* MOTION: glide added (s), vibrato (semitones), its delay (s), tremolo's depth */
} partprm;
static float g_last[FP_PARTS], g_from[FP_PARTS];     /* MOTION's glide: a part's last note, and where the notes of that moment glide from */
static uint32_t g_stamp[FP_PARTS];                   /* (the block and step of that moment: a chord's notes glide from one place) */
static partprm PR[FP_PARTS];
static uint32_t drift_t;                             /* where DRIFT's slow wander is: 256 a move, a move every two beats */
#ifdef FP_TEST_TRACE
void fp_test_note(int part, int note, float vel, uint32_t own, int sub);   /* (the bench: every note that starts) */
#endif
static float gx[FP_PARTS][FP_TAKES + 1][3]; static uint8_t gon[FP_PARTS][FP_TAKES + 1];   /* expression for a whole group */
static float beat_len = 22050;

/* ---- the first step's side ------------------------------------------------------------------------------------ */
static int op_is_move(int k) { return k >= OP_BEND && k <= OP_GSLIDE; }
static void op_push(int vi, int kind, int a, float val)
{
  voice *v = &V[vi];
  if (op_is_move(kind))                              /* of the moves in one step, the last one counts */
    for (int i = v->nops - 1; i >= 0 && v->ops[i].sub == cur_sub && op_is_move(v->ops[i].kind); i--)
      if (v->ops[i].kind == kind) { v->ops[i].v = val; return; }
  if (v->nops >= FP_OPS) {
    if (op_is_move(kind)) return;
    int k = -1;                                      /* a note needs the room: a move gives way */
    for (int i = v->nops - 1; i >= 0; i--) if (op_is_move(v->ops[i].kind)) { k = i; break; }
    if (k < 0) k = 0;
    for (int i = k; i < v->nops - 1; i++) v->ops[i] = v->ops[i + 1];
    v->nops--;
  }
  vop *o = &v->ops[v->nops++];
  o->sub = (uint8_t)cur_sub; o->kind = (uint8_t)kind; o->a = (uint8_t)a; o->pad = 0; o->v = val;
}
static int voice_find(uint32_t own) { for (int i = 0; i < FP_VOICES; i++) if (V[i].c_on && V[i].c_owner == own) return i; return -1; }
static int voice_alloc(void)
{
  int lim = fp_voice_limit, n = 0, best = -1; float bl = 1e9f;
  if (lim < 2) lim = 2;
  for (int i = 0; i < FP_VOICES; i++) n += V[i].c_on;
  if (n < lim) for (int i = FP_VOICES - 1; i >= 0; i--) if (!V[i].c_on) return i;      /* (the second core's first) */
  for (int i = 0; i < FP_VOICES; i++) if (V[i].c_on && !V[i].c_gate && V[i].r.env < bl) { bl = V[i].r.env; best = i; }
  if (best < 0) { uint32_t old = 0xFFFFFFFFu; for (int i = 0; i < FP_VOICES; i++) if (V[i].c_on && V[i].c_age < old) { old = V[i].c_age; best = i; } }
  if (best < 0) best = 0;
  return best;
}

static void voice_on(uint32_t own, int group, int part, int note, float vel, int autop)
{
  const partprm *p = &PR[part];
  int si = p->sound; const fp_sound *s = SND(si);
  if (vel < 0.02f) vel = 0.02f; if (vel > 1) vel = 1;
  if (!is_kit(s)) { note += 12 * p->oct + fp_sound_oct(si); if (note < 0) note = 0; if (note > 127) note = 127; }
  if (n_onr >= FP_ONR) return;
  onrec *o = &ONR[n_onr];
  o->part = (uint8_t)part; o->note = (uint8_t)note; o->autop = (uint8_t)autop; o->loop = (own & (OWN_LOOP | OWN_FIELD)) != 0; o->sound = (uint8_t)si;
  o->vel = vel; o->seed = ++vage; o->lane = o->loop ? dice_lane(p->seed, own) | 1u : 0u;
  o->from = (float)note;
  if (!is_kit(s)) {                                   /* GLIDE: a note slides in from the part's last one, a chord's notes from one place */
    uint32_t stamp = (fp_st.blocks << 6) + (uint32_t)cur_sub + 1u;
    if (stamp != g_stamp[part]) { g_from[part] = g_stamp[part] ? g_last[part] : (float)note; g_stamp[part] = stamp; }
    if (p->porta > 0) o->from = g_from[part];
    g_last[part] = (float)note;
  }
#ifdef FP_TEST_TRACE
  fp_test_note(part, note, vel, own, cur_sub);
#endif
  o->g_on = gon[part][group]; o->gb = gx[part][group][0]; o->gp = gx[part][group][1]; o->gs = gx[part][group][2];
  if (s->mono)                                        /* one voice a group: a new note takes it over and glides there */
    for (int i = 0; i < FP_VOICES; i++) {
      voice *v = &V[i];
      if (v->c_on && v->c_gate && v->c_group == group && v->c_part == part && v->c_sound == si) {
        v->c_owner = own; v->c_autop = (uint8_t)autop; v->c_age = vage;
        op_push(i, OP_RETRIG, n_onr++, 0);
        return;
      }
    }
  if (s->kind == K_DRUM) {
    int d = drum_of(note);
    if (d == 6 || d == 8)                              /* a closed hat chokes the open one */
      for (int i = 0; i < FP_VOICES; i++) if (V[i].c_on && V[i].c_kind == K_DRUM && V[i].c_part == part && V[i].c_drum == 10) { V[i].c_gate = 0; V[i].c_owner = 0; op_push(i, OP_CHOKE, 0, 0); }
  }
  int idx = voice_alloc();
  voice *v = &V[idx];
  v->c_on = 1; v->c_gate = 1; v->c_part = (uint8_t)part; v->c_group = (uint8_t)group; v->c_sound = (uint8_t)si; v->c_kind = (uint8_t)s->kind;
  v->c_drum = (uint8_t)(s->kind == K_DRUM ? drum_of(note) : 0); v->c_loop = o->loop; v->c_autop = (uint8_t)autop; v->c_owner = own; v->c_age = vage;
  op_push(idx, OP_ON, n_onr++, 0);
  vgen[idx]++;
#ifdef FP_HOST
  fp_held[idx] = 0;
#endif
}
static void voice_off(uint32_t own, float lift)
{
#ifdef FP_HOST
  held_end(own);
#endif
  int i = voice_find(own);
  if (i < 0 || !V[i].c_gate) return;
  V[i].c_gate = 0; V[i].c_owner = 0;                   /* (it answers to no one now: the slot's next note is another voice) */
  op_push(i, OP_OFF, 0, lift);
}
static void voices_off_where(int part, int group, int loops_only)   /* group < 0: every group of the part; part < 0: all */
{
  for (int i = 0; i < FP_VOICES; i++) {
    voice *v = &V[i];
#ifdef FP_HOST
    if (!v->c_on && fp_held[i] && (part < 0 || v->c_part == part) && (group < 0 || v->c_group == group) && (!loops_only || v->c_loop)) fp_held[i] = 0;
#endif
    if (!v->c_on) continue;
    if (part >= 0 && v->c_part != part) continue;
    if (group >= 0 && v->c_group != group) continue;
    if (loops_only && !v->c_loop) continue;
    v->c_gate = 0; v->c_owner = 0;
    op_push(i, OP_KILL, 0, 0);
  }
}
static void voice_move(uint32_t own, int k, float val) { int i = voice_find(own); if (i >= 0) op_push(i, OP_BEND + k, 0, val); }
static void group_move(int part, int group, int k, float val)       /* k = 3: the pad let go of the group */
{
  if (k >= 3) gon[part][group] = 0;
  else {
    if (!gon[part][group]) { gx[part][group][0] = 0; gx[part][group][1] = -1; gx[part][group][2] = 0; gon[part][group] = 1; }
    gx[part][group][k] = val;
  }
  for (int i = 0; i < FP_VOICES; i++) if (V[i].c_on && V[i].c_autop && V[i].c_part == part && V[i].c_group == group) op_push(i, k >= 3 ? OP_GOFF : OP_GBEND + k, 0, val);
}

/* ---- the voices' step ----------------------------------------------------------------------------------------- */
static void env_setup(vrender *v, const fp_sound *s, const partprm *p)
{
  float a = s->atk * p->atk, r = s->rel * p->rel;
  if (p->atk > 1.0f && a < (p->atk - 1.0f) * 0.01f) a = (p->atk - 1.0f) * 0.01f;   /* (ATTACK past the middle reaches 150 ms on
                                                        every sound, also one whose own attack is a click) */
  if (a < 0.0005f) a = 0.0005f;
  v->a_inc = 1.0f / (a * SR);
  v->d_coef = f_coef(s->dec * 0.4f, SR);
  v->r_coef = f_coef((r < 0.004f ? 0.004f : r) * 0.4f, SR);
  v->sus = s->sus;
}
static inline float drum_atk(float t, float a)      /* ATTACK on a kit, t s into the hit: right of the middle the hit fades in
                                                        (up to 40 ms: brushed), left of it its first 6 ms are pushed (up to
                                                        twice as loud at the start: a click). (In the middle: untouched.) */
{
  if (a > 0) { float T = a * 0.08f; return t < T ? t / T : 1.0f; }
  return t < 0.006f ? 1.0f - 2.0f * a * (1.0f - t * (1.0f / 0.006f)) : 1.0f;
}
static void drum_start(vrender *v, int d, float vel)
{
  v->drum = (uint8_t)d; v->d_t = 0; v->d_ph = 0; v->d_clap = DRUMS[d].clap ? 3 : 0; v->d_cnt = 0;
  v->d_ta = DRUMS[d].tone * vel; v->d_na = (DRUMS[d].nlev + (DRUMS[d].metal ? 1.0f : 0.0f)) * vel;
  v->roll = 0;
}
static const float GEN_HOME[GENN] = { 0.0f, 0.5f, 0.8660254f, 1.0f, 0.8660254f, 0.5f, 0.0f, -0.5f, -0.8660254f, -1.0f, -0.8660254f, -0.5f };
static void op_apply(vrender *v, int idx, const vop *op)
{
  switch (op->kind) {
  case OP_ON: {
    const onrec *o = &ONR[op->a]; const fp_sound *s = SND(o->sound);
    memset(v, 0, sizeof *v);
    v->on = 1; v->gate = 1; v->part = o->part; v->note = o->note; v->kind = (uint8_t)s->kind; v->autop = o->autop; v->loop = o->loop;
    v->s = s; v->vel = o->vel; v->fresh = 1; v->note_cur = o->from;
    if (PR[o->part].porta > 0) v->gl = f_abs((float)o->note - o->from) / (s->porta + PR[o->part].porta);
    v->nz = 0x9E3779B9u ^ (o->seed * 2654435761u); if (!v->nz) v->nz = 1;
    { int w = o->note * 37, q = (int)((float)w * (1.0f / 13.0f) + 0.01f);   /* w mod 13, without an integer divide (felucca-bsp docs/CPU.md) */
      v->pan = ((float)(w - 13 * q) - 6.0f) * (0.3f / 6.0f); }
    v->fe = 1; v->est = 1; v->pbase = -1.0f;
    v->g_on = o->g_on; v->gb = o->gb; v->gp = o->gp; v->gs = o->gs;
    env_setup(v, s, &PR[o->part]);
    if (s->kind == K_STR) { memset(STR[idx], 0, sizeof STR[idx]); v->exc_amp = 0.75f + 0.25f * o->vel;   /* (the strike is in the level already) */ v->exc_n = -1; }
    if (s->kind == K_DRUM) drum_start(v, drum_of(o->note), strike_gain(o->vel));
    if (s->kind == K_WT) v->wpos = -1.0f;
#ifdef FP_HOST
    if (s->kind == K_SMP) {                          /* the sample for this key and strike: the nearest key, then the nearest strike */
      int k = o->sound - FP_SOUNDS; const fp_pack_info *pi = &fp_pk[k];
      uint32_t g = fp_pk_gen[k]; __atomic_thread_fence(__ATOMIC_ACQUIRE);
      int key = pi->drums ? 36 + drum_of(o->note) : o->note, vel = (int)(o->vel * 127.0f + 0.5f), best = -1, bd = 1 << 30;
      for (int j = 0; j < pi->n && j < FP_PREG; j++) {
        const fp_preg *r = &pi->r[j];
        int dk = key < r->lokey ? r->lokey - key : key > r->hikey ? key - r->hikey : 0;
        int dv = vel < r->lovel ? r->lovel - vel : vel > r->hivel ? vel - r->hivel : 0;
        int d = dk * 256 + dv;
        if (d < bd) { bd = d; best = j; }
      }
      if (!g || best < 0 || !fp_pk_pcm || (pi->drums && bd >= 256)) { v->on = 0; break; }   /* (a kit's pad with no sample is silent) */
      v->pk = (uint8_t)k; v->reg = (uint8_t)best; v->pkgen = g; v->spos = 0; v->sfr = 0; v->sdc = 0;
    }
#endif
    if (s->kind == K_SWARM) for (int j = 0; j < SWN; j++) v->sw[j] = 0.5f + 0.5f * noise(&v->nz);   /* each starts somewhere of its own */
    if (s->kind == K_GEN) {
      for (int j = 0; j < GENN; j++) { v->ga[j] = GEN_HOME[j]; v->gd[j] = 1.0f; }
      v->gi = 1; v->gy0 = GEN_HOME[0]; v->gy1 = GEN_HOME[1]; v->ginv = (float)GENN;
    }
    v->dlane = o->lane;
    break; }
  case OP_RETRIG: {
    const onrec *o = &ONR[op->a];
    if (!v->on) break;
    v->note = o->note; v->vel = o->vel; v->autop = o->autop; v->choke = 0; v->bend_t = 0; v->slide_t = 0; v->press_t = 0; v->fe = 1; v->mt = 0; v->pbase = -1.0f;
    v->gl = PR[o->part].porta > 0 ? f_abs((float)o->note - v->note_cur) / (v->s->porta + PR[o->part].porta) : 0.0f;
    break; }
  case OP_OFF:
    if (!v->on || !v->gate) break;
    v->gate = 0; v->lift = op->v;
    /* a drum rings out; one that was held a while and is flicked off is choked, as a hand stops a cymbal (a tap, however
       quick, rings) */
    if (v->kind == K_DRUM) { v->choke = !v->autop && v->d_t > 0.15f && op->v > 0.6f; break; }
#ifdef FP_HOST
    if (v->kind == K_SMP && fp_pk[v->pk].r[v->reg].loop == PL_ONESHOT) break;   /* a one-shot sample (a pack's drum) plays to its end */
#endif
    {                                                  /* LIFT: a quick lift ends the note short, a slow one lets it ring */
      float r = v->s->rel * PR[v->part].rel * (1.6f - 1.3f * op->v);
      v->r_coef = f_coef((r < 0.004f ? 0.004f : r) * 0.4f, SR);
      v->est = 3;
    }
    break;
  case OP_KILL:
    if (!v->on) break;
    v->gate = 0;
    if (v->kind != K_DRUM) { v->r_coef = f_coef(0.03f, SR); v->est = 3; }
    break;
  case OP_CHOKE: if (v->on) { v->gate = 0; v->d_na *= 0.2f; } break;
  case OP_BEND: v->bend_t = op->v; break;
  case OP_PRESS: v->press_t = op->v; break;
  case OP_SLIDE: v->slide_t = op->v; break;
  case OP_GBEND: case OP_GPRESS: case OP_GSLIDE:
    if (!v->g_on) { v->gb = 0; v->gp = -1; v->gs = 0; v->g_on = 1; }
    if (op->kind == OP_GBEND) v->gb = op->v; else if (op->kind == OP_GPRESS) v->gp = op->v; else v->gs = op->v;
    break;
  case OP_GOFF: v->g_on = 0; break;
  default: break;
  }
}

#define ENV_STEP() switch (est) { case 1: env += a_inc; if (env >= 1) { env = 1; est = 2; } break; \
  case 2: env = sus + (env - sus) * d_coef; break; default: env *= r_coef; break; }

/* one voice, one step (FP_SUB frames) into out */
static void voice_render(vrender *v, int idx, float *out)
{
  const fp_sound *s = v->s; const partprm *p = &PR[v->part];
  const int n = FP_SUB;
#ifdef FP_HOST
  if (v->kind == K_SMP && fp_pk_gen[v->pk] != v->pkgen) { v->on = 0; for (int i = 0; i < n; i++) out[i] = 0; return; }   /* its sound is being
                                                        replaced: not one more read of the samples */
#endif
  /* what the finger says, smoothed (a new voice starts where the finger is) */
  float k = v->fresh ? 1.0f : 0.35f;
  float gb = 0, gs = 0, gp = -1;
  if (v->g_on) { gb = v->gb; gp = v->gp; gs = v->gs; }
  float pt = v->autop ? (gp >= 0 ? gp : 0.72f) : v->press_t;
  float bt = v->bend_t + (v->autop ? gb : 0), st = v->slide_t + (v->autop ? gs : 0);
  if (v->dlane && p->drift > 0.0f) {                 /* DRIFT: what plays by itself leans in and out, each note its own slow way */
    float a = (float)((int32_t)dice_drift(v->dlane, drift_t) - 32768) * (1.0f / 32768.0f);
    float b = (float)((int32_t)dice_drift(v->dlane ^ 0x9E3779B9u, drift_t) - 32768) * (1.0f / 32768.0f);
    pt += a * p->drift * 0.5f; if (pt < 0.03f) pt = 0.03f; if (pt > 1.0f) pt = 1.0f;
    st += b * p->drift * 0.7f;
  }
  if (st > 1) st = 1; if (st < -1) st = -1;
  v->bend += (bt - v->bend) * k; v->press += (pt - v->press) * k; v->slide += (st - v->slide) * k;
  if (f_abs(v->bend - bt) < 1e-5f) v->bend = bt; if (f_abs(v->press - pt) < 1e-5f) v->press = pt; if (f_abs(v->slide - st) < 1e-5f) v->slide = st;
  v->fresh = 0;
  float press = v->press * p->press; if (press > 1.3f) press = 1.3f;
  if (v->pbase < 0.0f || press < v->pbase) v->pbase = press;
  float slide = fp_prm.slide_knob ? v->slide + (p->slide - 1.0f) : v->slide * p->slide;   /* (no pad: the knob is the slide) */
  float dts = (float)n * ISR;
  v->t += dts;

  if (v->kind == K_DRUM) {
    const drumdef *d = &DRUMS[v->drum]; const kitdef *kt = &KITS[(int)s->shape];
    float decm = kt->decay * f_exp2(slide * 1.6f + (p->rel - 1.0f) * 0.5f) * (v->choke ? 0.12f : 1.0f);
    float pr = f_exp2((v->bend * p->glide + (p->tone - 0.5f) * 14.0f) * (1.0f / 12.0f)) * kt->pitch;
    float tco = f_coef(d->tdec * decm * 0.45f, SR), nco = f_coef(d->ndec * decm * (v->gate || v->drum != 10 ? 1.0f : 0.25f) * 0.45f, SR);
    float sw = d->sweep * kt->sweep * (1.0f - 2.0f * p->dat), swc = f_coef(d->tsw * 0.6f, SR);   /* ATTACK: the body's pitch drop
                                                        twice as deep at the left, none at the right */
    float f0 = d->f0 * pr * f_exp2(slide * 0.25f) * ISR;   /* (and the drum's body a little higher or lower) */
    svfc c; svf_set(&c, d->nfreq * pr * (0.7f + 0.6f * v->vel) * f_exp2(slide), 0.9f);   /* SLIDE: the noise brighter or darker */
    float mf[4] = { 0, 0, 0, 0 };
    if (d->metal == 1) { mf[0] = 3160 * pr * ISR; mf[1] = 4273 * pr * ISR; mf[2] = 5391 * pr * ISR; mf[3] = 7101 * pr * ISR; }
    if (d->metal == 2) { mf[0] = 540 * pr * ISR; mf[1] = 800 * pr * ISR; }
    float swv = sw * f_exp2(-v->d_t / (d->tsw * 0.6f) * 1.44f);
    /* PRESS after the hit: held down hard it rolls, sixteenths, then thirty-seconds */
    if (v->gate && !v->autop && v->press_t * p->press > 0.42f) {
      v->roll += (float)n;
      float iv = beat_len * (v->press_t * p->press > 0.8f ? 0.125f : 0.25f);
      if (v->roll >= iv) { float lv = f_clamp(v->press_t * p->press, 0, 1); drum_start(v, v->drum, lv * lv * 0.8f); swv = sw; }
    }
    float ic1 = v->f.ic1, ic2 = v->f.ic2, d_ta = v->d_ta, d_na = v->d_na, d_ph = v->d_ph; uint32_t nz = v->nz;
    int nm = d->metal == 1 ? 4 : 2, clapn = (int)(0.011f * SR);
    float dg = s->gain * DRUM_LVL[v->drum];          /* (the drum's place in the kit's mix) */
    for (int i = 0; i < n; i++) {
      float o = 0;
      if (d_ta > 0.0002f) { d_ph += f0 * (1.0f + swv); if (d_ph >= 1) d_ph -= 1; o += fsin(d_ph) * d_ta; d_ta *= tco; swv *= swc; }
      if (d_na > 0.0002f) {
        float nzv = 0, v1, v2;
        if (d->metal) { for (int m = 0; m < nm; m++) { v->d_mph[m] += mf[m]; if (v->d_mph[m] >= 1) v->d_mph[m] -= 1; nzv += v->d_mph[m] < 0.5f ? 0.25f : -0.25f; } nzv += noise(&nz) * d->nlev; }
        else nzv = noise(&nz) * 0.7f * kt->noise;
        SVF_STEP(ic1, ic2, c, nzv, v1, v2);
        o += (d->hp ? nzv - c.k * v1 - v2 : v1 * 1.6f) * d_na; d_na *= nco;
        if (v->d_clap) { v->d_cnt++; if (v->d_cnt > clapn) { v->d_cnt = 0; v->d_clap--; d_na = v->vel * 0.9f; } }
      }
      if (kt->crush > 0) { v->d_hold += 0.16f; if (v->d_hold >= 1) { v->d_hold -= 1; v->fbz = (float)(int)(o * 12.0f) * (1.0f / 12.0f); } o = v->fbz; }
      if (p->dat != 0.0f) o *= drum_atk(v->d_t + (float)i * ISR, p->dat);
      out[i] = o * dg;
    }
    v->f.ic1 = snap0(ic1); v->f.ic2 = snap0(ic2); v->d_ta = d_ta; v->d_na = d_na; v->d_ph = d_ph; v->nz = nz;
    v->d_t += dts;
    v->env = d_ta > d_na * 0.5f ? d_ta : d_na * 0.5f;
    if (d_ta < 0.0003f && d_na < 0.0003f && !(v->gate && !v->autop && v->press_t > 0.3f)) v->on = 0;
    if (v->d_t > 6) v->on = 0;
    return;
  }

  /* pitch: the note (gliding there if mono), the bend as far as GLIDE lets it, vibrato from PRESS and by itself */
  if (p->porta > 0 && v->gl > 0) {                    /* GLIDE: straight there, in the knob's time (added to the sound's own) */
    float d = (float)v->note - v->note_cur, st = v->gl * dts;
    v->note_cur = d > st ? v->note_cur + st : d < -st ? v->note_cur - st : (float)v->note;
  } else if (s->porta > 0) { float pc = 1.0f - f_coef(s->porta, SR / (float)n); v->note_cur += ((float)v->note - v->note_cur) * pc; }
  else v->note_cur = (float)v->note;
  v->vibph += 5.6f * dts; if (v->vibph >= 1) v->vibph -= 1;
  float vd = s->pvib * press;
  if (s->vibd > 0 && v->t > s->vibdly) { float rmp = (v->t - s->vibdly) * 3.0f; vd += s->vibd * (rmp > 1 ? 1 : rmp); }
  float mr = 0;                                       /* MOTION: the late vibrato and tremolo, faded in over a quarter of a second after DELAY */
  v->mt += dts;
  if ((p->vib > 0 || p->trem > 0) && v->mt > p->vdly) { mr = (v->mt - p->vdly) * 4.0f; if (mr > 1) mr = 1; vd += p->vib * mr; }
  float pn = v->note_cur + v->bend * p->glide + (vd != 0 ? vd * fsin(v->vibph) : 0.0f);
  float freq = f_mtof(pn);
  if (freq > SR * 0.45f) freq = SR * 0.45f;
  float dt1 = freq * ISR, dt0 = v->dt > 0 ? v->dt : dt1, ddt = (dt1 - dt0) * (1.0f / (float)n);
  v->dt = dt1;
  /* the filter */
  float tone = (p->tone - 0.5f) * 2.0f;
  float cn = s->cut + s->ktrk * ((float)v->note - 60.0f) + tone * 30.0f + s->fenv * v->fe * (s->kind == K_FM || s->kind == K_WT ? 0 : 1)
           + s->pcut * press + s->scut * slide + s->vcut * (v->vel - 0.5f) * 2.0f;
  if (cn > 136) cn = 136; if (cn < 16) cn = 16;
  svfc c; svf_set(&c, f_mtof(cn), 0.6f + s->res * 9.0f);
  float fco = f_coef(s->fdec, SR / (float)n);
  /* level */
  /* STRIKE sets where a note starts (strike_gain: FEEL's curve), PRESS where it goes: the louder of the two, so a soft
     touch that is leant into swells to full and a hard one is not made quieter by a light hand after it (ROLI's
     "bloom"; the press curve is weighted to the top). A sound that PRESS drives (pamp) takes its level from the press
     more, the strike less. A plucked or struck sound blooms less than one that is held. */
  float pa = s->pamp, pe = press > 1 ? 1 : press;
  float vg = strike_gain(v->vel), pc = pe * (0.3f + 0.7f * pe);
  float vl = v->kind == K_STR ? f_sqrt(vg) : vg;         /* (a string: the strike is in how hard it is plucked and bowed too) */
  float bl = pc * (s->cat == CAT_KEYS ? 0.9f : 1.15f);
  float lv = vl > bl ? vl : bl;
  float pd = pc * 1.25f, ps = 0.55f * vl;               /* (a PRESS sound still speaks when touched lightly) */
  float g1 = (lv * (1.0f - pa) + pa * (pd > ps ? pd : ps)) * s->gain;
  if (mr > 0 && p->trem > 0) g1 *= 1.0f - p->trem * mr * (0.5f - 0.5f * fsin(v->vibph + 0.25f));   /* (in step with the vibrato) */
  float g0 = v->g, dg = (g1 - g0) * (1.0f / (float)n);
  v->g = g1;
  float mod = s->pmod * press + s->smod * slide;
  /* a held note that is leant on decays no further than the press holds it (a struck or plucked sound a little less):
     a key that fades can be held up by pressing in, and comes back up when pressed again */
  /* leaning in is pressing harder than the touch has rested: a key resting at its own press, a finger that landed and
     settled, or a key that sends no press at all hold nothing up, and a struck sound under them fades as it should */
  float sus = v->sus, lean = v->pbase < 1.0f ? (pe - v->pbase) / (1.0f - v->pbase) : 0.0f;
  lean = lean < 0.0f ? 0.0f : lean > 1.0f ? 1.0f : lean;
  float ph = lean * (0.3f + 0.7f * lean);
  if (v->gate) {                                     /* (and one that is not leant on settles lower: the swell has room) */
    sus *= 0.6f + 0.4f * pc;
    float hold = ph * (s->cat == CAT_KEYS ? 0.8f : 0.95f); if (hold > sus) sus = hold;
  }
  float env = v->env, a_inc = v->a_inc, d_coef = v->d_coef, r_coef = v->r_coef; int est = v->est;
  float ic1 = v->f.ic1, ic2 = v->f.ic2, v1, v2;

  if (v->kind == K_VA) {
    float tim = f_clamp(s->shape + mod * 0.5f + tone * 0.15f, 0, 1);
    float sq = tim < 0.5f ? tim * 2.0f : 1.0f, pw = tim < 0.5f ? 0.5f : 0.5f - (tim - 0.5f) * 0.84f;
    float r2 = f_exp2((s->tune2 + s->det * 0.01f) * (1.0f / 12.0f)), mix2 = s->mix2, sub = s->sub, nl = s->noise * (0.4f + 0.6f * pe);
    float dt = dt0, ph1 = v->ph1, ph2 = v->ph2, phs = v->phs; uint32_t nz = v->nz;
    for (int i = 0; i < n; i++) {
      dt += ddt;
      ph1 += dt; if (ph1 >= 1) ph1 -= 1;
      float o = 2.0f * ph1 - 1.0f - pblep(ph1, dt);
      if (sq > 0.001f) { float p2 = ph1 + pw; if (p2 >= 1) p2 -= 1; float s2 = 2.0f * p2 - 1.0f - pblep(p2, dt); o -= s2 * sq; }
      if (mix2 > 0) { float d2 = dt * r2; ph2 += d2; if (ph2 >= 1) ph2 -= 1; o += (2.0f * ph2 - 1.0f - pblep(ph2, d2)) * mix2; }
      if (sub > 0) { phs += dt * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub; }
      if (nl > 0) o += noise(&nz) * nl;
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o * 0.5f, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->ph1 = ph1; v->ph2 = ph2; v->phs = phs; v->nz = nz;
  } else if (v->kind == K_FM) {
    float idx0 = s->shape + s->fenv * v->fe + mod * 2.2f + tone * 1.5f + (v->vel - 0.5f) * s->shape * 0.8f; if (idx0 < 0) idx0 = 0;
    float ix = idx0 * 0.159155f, fb = s->pw * 0.35f, rt = s->tune2, mix2 = s->mix2, sub = s->sub;
    float r2 = f_exp2(s->det * 0.01f * (1.0f / 12.0f));
    float dt = dt0, ph1 = v->ph1, ph2 = v->ph2, ph3 = v->ph3, phs = v->phs, fbz = v->fbz;
    for (int i = 0; i < n; i++) {
      dt += ddt;
      ph2 += dt * rt; if (ph2 >= 1) ph2 -= (float)(int)ph2;
      float m = fsin(ph2 + fb * fbz); fbz = m;
      ph1 += dt; if (ph1 >= 1) ph1 -= 1;
      float o = fsin(ph1 + ix * m);
      if (mix2 > 0) { ph3 += dt * r2; if (ph3 >= 1) ph3 -= 1; o += fsin(ph3 + ix * m) * mix2; }
      if (sub > 0) { phs += dt * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub; }
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o * 0.5f, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->ph1 = ph1; v->ph2 = ph2; v->ph3 = ph3; v->phs = phs; v->fbz = fbz;
  } else if (v->kind == K_STR) {                     /* a string that is plucked, and bowed by PRESS */
    int16_t *dl = STR[idx];
    float damp = f_clamp(1.0f - s->pw + slide * s->smod + tone * 0.3f + (v->vel - 0.5f) * 0.2f, 0.06f, 1.0f);
    float D1 = SR / freq - (1.0f - damp) / damp - 1.0f; if (D1 < 2) D1 = 2; if (D1 > STRN - 8) D1 = STRN - 8;
    float D0 = v->dlen > 0 ? v->dlen : D1, dD = (D1 - D0) * (1.0f / (float)n); v->dlen = D1;
    float t60 = v->gate ? 0.25f + s->sus * 9.0f + ph * 8.0f : 0.05f + s->rel * p->rel * (1.6f - 1.3f * v->lift);   /* (leant on, it rings on) */
    float fbk = f_exp2(-9.97f / (freq * t60)); if (fbk > 0.9995f) fbk = 0.9995f;
    float bright = f_clamp(0.21f + s->shape * 0.8f + v->vel * 0.13f + tone * 0.3f, 0.05f, 1.0f);   /* (the strike brightens a little: its level is the level law's) */
    /* (a light touch draws the bow too; PRESS bows any string, as an e-bow does a plucked one) */
    float bow = ((s->mix2 + 0.6f * vl) * 0.4f + mod * 0.3f + pc * 0.35f) * (v->gate ? 1.0f : 0.0f) * 0.09f; if (bow < 0) bow = 0;
    float sub = s->sub, dcc = 31.4f * ISR;         /* (the loop forgets what stands still: no DC builds up under the bow) */
    if (v->exc_n < 0) v->exc_n = (int)D1 + 1;
    int dw = v->dw, exc_n = v->exc_n; float dlp = v->dlp, exc_lp = v->exc_lp, dcx = v->dcx, phs = v->phs, exa = v->exc_amp * s->noise; uint32_t nz = v->nz;
    for (int i = 0; i < n; i++) {
      D0 += dD;
      float rp = (float)(dw + STRN) - D0; int i0 = (int)rp; float fr = rp - (float)i0;
      float a = (float)dl[i0 & (STRN - 1)], b = (float)dl[(i0 + 1) & (STRN - 1)];
      float y = (a + (b - a) * fr) * (1.0f / STRSC);
      dlp += (y - dlp) * damp;
      float ex = 0;
      if (exc_n > 0) { exc_n--; ex = noise(&nz) * exa; }
      if (bow > 0) ex += noise(&nz) * bow;
      exc_lp += (ex - exc_lp) * bright;
      float fbv = dlp * fbk; dcx += (fbv - dcx) * dcc;
      float wv = exc_lp + fbv - dcx;
      if (wv > 1.99f) wv = 1.99f; if (wv < -1.99f) wv = -1.99f;
      dl[dw] = (int16_t)((int)(wv * STRSC + 32768.5f) - 32768); dw = (dw + 1) & (STRN - 1);
      float o = y;
      if (sub > 0) { phs += dt1 * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub * f_abs(y) * 3.0f; }
      switch (est) { case 1: env += a_inc; if (env >= 1) { env = 1; est = 2; } break; case 2: break; default: env *= r_coef; break; }
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->dw = dw; v->exc_n = exc_n; v->dlp = snap0(dlp); v->exc_lp = snap0(exc_lp); v->dcx = snap0(dcx); v->phs = phs; v->nz = nz;
  } else if (v->kind == K_WT) {                      /* a wavetable: the finger moves through its eight waves */
    int tab = (int)s->pw; if (tab < 0) tab = 0; if (tab >= FPW_TABLES) tab = FPW_TABLES - 1;
    const int8_t (*T)[FPW_MIPS][FPW_LEN] = FPW[tab];
    float w1 = f_clamp(s->shape + s->fenv * v->fe + mod + tone * 0.2f + (v->vel - 0.5f) * 0.1f, 0.0f, 1.0f) * (float)(FPW_FRAMES - 1);
    float w0 = v->wpos < 0.0f ? w1 : v->wpos, dw = (w1 - w0) * (1.0f / (float)n);
    v->wpos = w1;
    float r2 = f_exp2((s->tune2 + s->det * 0.01f) * (1.0f / 12.0f)), mix2 = s->mix2, sub = s->sub, nl = s->noise * (0.4f + 0.6f * pe);
    /* the version of each wave whose harmonics stay under half the sample rate at this pitch (a little over is not heard) */
    float top = SR * 0.6f / freq, top2 = top / r2;
    int m1 = 0, m2 = 0;
    while (m1 < FPW_MIPS - 1 && (float)FPW_HARM[m1] > top) m1++;
    while (m2 < FPW_MIPS - 1 && (float)FPW_HARM[m2] > top2) m2++;
    float dt = dt0, ph1 = v->ph1, ph2 = v->ph2, phs = v->phs; uint32_t nz = v->nz;
    for (int i = 0; i < n; i++) {
      dt += ddt; w0 += dw;
      int fi = (int)w0; if (fi > FPW_FRAMES - 2) fi = FPW_FRAMES - 2;
      float fw = w0 - (float)fi;
      ph1 += dt; if (ph1 >= 1) ph1 -= 1;
      float x = ph1 * (float)FPW_LEN; int xi = (int)x & (FPW_LEN - 1), xj = (xi + 1) & (FPW_LEN - 1); float xf = x - (float)(int)x;
      const int8_t *ta = T[fi][m1], *tb = T[fi + 1][m1];
      float ya = (float)ta[xi] + (float)(ta[xj] - ta[xi]) * xf, yb = (float)tb[xi] + (float)(tb[xj] - tb[xi]) * xf;
      float o = ya + (yb - ya) * fw;
      if (mix2 > 0) {
        ph2 += dt * r2; if (ph2 >= 1) ph2 -= 1;
        x = ph2 * (float)FPW_LEN; xi = (int)x & (FPW_LEN - 1); xj = (xi + 1) & (FPW_LEN - 1); xf = x - (float)(int)x;
        ta = T[fi][m2]; tb = T[fi + 1][m2];
        ya = (float)ta[xi] + (float)(ta[xj] - ta[xi]) * xf; yb = (float)tb[xi] + (float)(tb[xj] - tb[xi]) * xf;
        o += (ya + (yb - ya) * fw) * mix2;
      }
      o *= 1.0f / 127.0f;
      if (sub > 0) { phs += dt * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub; }
      if (nl > 0) o += noise(&nz) * nl;
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o * 0.8f, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->ph1 = ph1; v->ph2 = ph2; v->phs = phs; v->nz = nz;
  } else if (v->kind == K_SWARM) {                   /* five sawtooths that pull on each other */
    static const float APART[SWN] = { -1.0f, -0.46f, 0.07f, 0.52f, 1.0f };
    float cents = s->det * (1.0f + slide * s->smod); if (cents < 0) cents = 0; if (cents > 90) cents = 90;
    float half = cents * 0.00057779f;                /* how far the outermost are from the note, as a share of its pitch */
    /* the pull is measured against the sound's own spread (about a half of that holds them together), so a finger
       that slides them apart also slides them out of each other's reach */
    float pull = f_clamp(s->mix2 + s->pmod * press, 0.0f, 1.6f) * 2.6f * s->det * 0.00057779f;
    /* where the flock is: the mean of their places on the circle. Each is drawn towards it, the more the further it is */
    float cs[SWN], sn[SWN], C = 0, S = 0, a0[SWN], da[SWN];
    for (int j = 0; j < SWN; j++) { cs[j] = fsin(v->sw[j] + 0.25f); sn[j] = fsin(v->sw[j]); C += cs[j]; S += sn[j]; }
    C *= 1.0f / SWN; S *= 1.0f / SWN;
    for (int j = 0; j < SWN; j++) {
      float r = 1.0f + half * APART[j] + pull * (S * cs[j] - C * sn[j]);
      a0[j] = dt0 * r; da[j] = (dt1 * r - a0[j]) * (1.0f / (float)n);
    }
    /* together they are louder than apart: some of that is taken back, the rest is what pressing in sounds like */
    float ac = f_abs(C), as = f_abs(S), flock = ac > as ? ac + 0.4f * as : as + 0.4f * ac;
    float lvl = 0.42f / (1.0f + 0.6f * flock), l0 = v->fbz > 0 ? v->fbz : lvl, dl = (lvl - l0) * (1.0f / (float)n);
    v->fbz = lvl;
    float sub = s->sub, nl = s->noise * (0.4f + 0.6f * pe), phs = v->phs; uint32_t nz = v->nz;
    float sw0 = v->sw[0], sw1 = v->sw[1], sw2 = v->sw[2], sw3 = v->sw[3], sw4 = v->sw[4];
    float i0 = a0[0], i1 = a0[1], i2 = a0[2], i3 = a0[3], i4 = a0[4];
    for (int i = 0; i < n; i++) {
      i0 += da[0]; i1 += da[1]; i2 += da[2]; i3 += da[3]; i4 += da[4];
      sw0 += i0; if (sw0 >= 1) sw0 -= 1; sw1 += i1; if (sw1 >= 1) sw1 -= 1; sw2 += i2; if (sw2 >= 1) sw2 -= 1;
      sw3 += i3; if (sw3 >= 1) sw3 -= 1; sw4 += i4; if (sw4 >= 1) sw4 -= 1;
      float o = 2.0f * (sw0 + sw1 + sw2 + sw3 + sw4) - (float)SWN
              - pblep(sw0, i0) - pblep(sw1, i1) - pblep(sw2, i2) - pblep(sw3, i3) - pblep(sw4, i4);
      l0 += dl; o *= l0;
      if (sub > 0) { phs += dt1 * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub; }
      if (nl > 0) o += noise(&nz) * nl;
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o * 0.5f, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->sw[0] = sw0; v->sw[1] = sw1; v->sw[2] = sw2; v->sw[3] = sw3; v->sw[4] = sw4; v->phs = phs; v->nz = nz;
#ifdef FP_HOST
  } else if (v->kind == K_SMP) {                     /* a pack's sample, read at the pitch played (4-point Hermite), through the filter */
    const fp_preg *r = &fp_pk[v->pk].r[v->reg];
    const int16_t *x = fp_pk_pcm + r->off;
    float ref = r->track ? r->root : (float)v->note;  /* (a kit's pad plays at its own pitch: only GLIDE and MOTION move it) */
    float st1 = r->rate * ISR * f_exp2((pn - ref) * (1.0f / 12.0f));
    if (st1 > 8.0f) st1 = 8.0f;
    float st0 = v->sdc > 0 ? v->sdc : st1, dst = (st1 - st0) * (1.0f / (float)n), stp = st0;
    v->sdc = st1;
    int32_t pos = v->spos, len = r->len, l0 = r->loop0, l1 = r->loop1;
    int lp = (r->loop == PL_CONT || (r->loop == PL_SUST && v->gate)) && l1 > l0 + 4 && l1 <= len;
    float fr = v->sfr, gs = r->gain * (1.0f / 32768.0f);
    for (int i = 0; i < n; i++) {
      float o = 0.0f;
      if (pos < len) {
        int32_t a = pos > 0 ? pos - 1 : 0, b1 = pos + 1, b2 = pos + 2;
        if (lp) { if (b1 >= l1) b1 -= l1 - l0; if (b2 >= l1) b2 -= l1 - l0; }
        if (b1 >= len) b1 = len - 1; if (b2 >= len) b2 = len - 1;
        float ym = (float)x[a], y0 = (float)x[pos], y1 = (float)x[b1], y2 = (float)x[b2];
        float c1 = 0.5f * (y1 - ym), c2 = ym - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym) + 1.5f * (y0 - y1);
        o = (((c3 * fr + c2) * fr + c1) * fr + y0) * gs;
        stp += dst; fr += stp;
        { int adv = (int)fr; fr -= (float)adv; pos += adv; }
        if (lp && pos >= l1) pos = l0 + (pos - l1) % (l1 - l0);
      }
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->spos = pos; v->sfr = fr;
    if (pos >= len) { est = 3; env = 0.0f; }          /* the sample has ended: so has the voice */
#endif
  } else {                                           /* K_GEN: a wave of twelve points that wander */
    float rough = f_clamp(s->shape + s->pmod * press, 0.0f, 0.7f);
    float wild = f_clamp(s->pw + s->smod * f_abs(slide), 0.0f, 0.85f), lo = 1.0f - wild, hi = 1.0f + wild;
    float sub = s->sub, dcc = 125.0f * ISR;          /* (what stands still is forgotten: no DC under the filter) */
    float dt = dt0, gph = v->gph, ginv = v->ginv, y0 = v->gy0, y1 = v->gy1, dcx = v->dcx, phs = v->phs; int gi = v->gi; uint32_t nz = v->nz;
    for (int i = 0; i < n; i++) {
      dt += ddt;
      gph += dt * ginv;
      if (gph >= 1.0f) {                             /* the next point: it has moved since it last came round */
        gph -= 1.0f; if (gph >= 1.0f) gph = 0.0f;
        if (++gi >= GENN) gi = 0;
        float a = v->ga[gi] + rough * noise(&nz) + (GEN_HOME[gi] - v->ga[gi]) * 0.08f;   /* (and it is drawn back to where it began) */
        if (a > 1.0f) a = 2.0f - a; if (a < -1.0f) a = -2.0f - a;
        float d = v->gd[gi] + wild * 0.5f * noise(&nz) + (1.0f - v->gd[gi]) * 0.08f;
        if (d < lo) d = lo + lo - d; if (d > hi) d = hi + hi - d;
        if (d < 0.15f) d = 0.15f;
        v->ga[gi] = a; v->gd[gi] = d;
        y0 = y1; y1 = a; ginv = (float)GENN / d;
      }
      float o = y0 + (y1 - y0) * gph;
      dcx += (o - dcx) * dcc; o -= dcx;
      if (sub > 0) { phs += dt * 0.5f; if (phs >= 1) phs -= 1; o += fsin(phs) * sub; }
      ENV_STEP();
      g0 += dg;
      SVF_STEP(ic1, ic2, c, o * 0.5f, v1, v2);
      out[i] = v2 * env * g0;
    }
    v->gph = gph; v->ginv = ginv; v->gy0 = y0; v->gy1 = y1; v->gi = gi; v->dcx = snap0(dcx); v->phs = phs; v->nz = nz;
  }
  v->env = env; v->est = (uint8_t)est; v->f.ic1 = snap0(ic1); v->f.ic2 = snap0(ic2);
  v->fe *= fco; if (v->fe < 1e-6f) v->fe = 0;
  /* gone when it has faded: let go, or a struck sound (no sustain) under a key or a finger that still holds it */
  if ((v->est == 3 || (v->est == 2 && v->sus <= 0.0f && v->kind != K_STR)) && v->env < 0.0006f) v->on = 0;
}

/* ---- the busses: what a core's voices sum into ---------------------------------------------------------------- */
enum { B_L, B_R, B_CHO, B_DLY, B_REV, B_N };
typedef struct { float x[B_N][FP_BLOCK]; float pk[FP_PARTS]; int used[B_N]; } bus_t;
static bus_t BUS[2];
typedef struct { float l0, r0, dl, dr, send[3]; } partmix;      /* a part's place in the mix: at the block's start, and its change a step */
static partmix PMX[FP_PARTS];
static int blk_frames, blk_sub;

/* A voice taken for a new note while its own still sounds (eight are few, and a release is long): what it last put on
   each bus fades out from there in a few milliseconds, so the note that is cut leaves no step, which would be a click. */
#define FP_TAKEN_C 0.995f
static float v_last[FP_VOICES][B_N], v_fade[FP_VOICES][B_N];
static uint8_t v_fading[FP_VOICES];
static void taken_run(bus_t *b, int i, int s0, int s1)
{
  if (!v_fading[i] || s1 <= s0) return;
  int any = 0;
  for (int k = 0; k < B_N; k++) {
    float g = v_fade[i][k];
    if (g == 0.0f) continue;
    float *x = b->x[k] + s0 * FP_SUB;
    for (int j = 0, n = (s1 - s0) * FP_SUB; j < n; j++) { g *= FP_TAKEN_C; x[j] += g; }
    if (g < 1e-6f && g > -1e-6f) g = 0.0f; else any = 1;
    v_fade[i][k] = g; b->used[k] = 1;
  }
  v_fading[i] = (uint8_t)any;
}

void fp_block_voices(int first, int last, int bus)
{
  bus_t *b = &BUS[bus & 1];
  float vb[FP_SUB];
  for (int k = 0; k < B_N; k++) { memset(b->x[k], 0, (size_t)blk_frames * sizeof(float)); b->used[k] = 0; }
  for (int t = 0; t < FP_PARTS; t++) b->pk[t] = 0;
  for (int i = first; i < last; i++) {
    voice *v = &V[i]; vrender *r = &v->r;
    int op = 0, nops = v->nops, f0 = 0;
    if (!r->on && !nops) { taken_run(b, i, 0, blk_sub); continue; }
    for (int s = 0; s < blk_sub; s++) {
      while (op < nops && v->ops[op].sub <= s) {
        if (v->ops[op].kind == OP_ON && r->on) {     /* taken: what it owed until now, then its last value on top */
          taken_run(b, i, f0, s); f0 = s;
          for (int k = 0; k < B_N; k++) v_fade[i][k] += v_last[i][k];
          v_fading[i] = 1;
        }
        op_apply(r, i, &v->ops[op++]);
      }
      if (!r->on) { if (op >= nops) break; continue; }
      int part = r->part;
      voice_render(r, i, vb);
      const partmix *m = &PMX[part];
      float gl = (0.5f - 0.5f * r->pan) * (m->l0 + m->dl * (float)s), gr = (0.5f + 0.5f * r->pan) * (m->r0 + m->dr * (float)s), gm = (gl + gr) * 0.5f;
      float *xl = b->x[B_L] + s * FP_SUB, *xr = b->x[B_R] + s * FP_SUB;
      for (int k = 0; k < FP_SUB; k++) { xl[k] += vb[k] * gl; xr[k] += vb[k] * gr; }
      float vl = r->on ? vb[FP_SUB - 1] : 0.0f;
      v_last[i][B_L] = vl * gl; v_last[i][B_R] = vl * gr;
      for (int e = 0; e < 3; e++) {
        float ge = gm * m->send[e];
        v_last[i][B_CHO + e] = ge < 1e-5f ? 0.0f : vl * ge;
        if (ge < 1e-5f) continue;
        float *xe = b->x[B_CHO + e] + s * FP_SUB;
        for (int k = 0; k < FP_SUB; k++) xe[k] += vb[k] * ge;
        b->used[B_CHO + e] = 1;
      }
      float pk = 0;
      for (int k = 0; k < FP_SUB; k += 4) { float a = f_abs(vb[k]); if (a > pk) pk = a; }
      pk *= gm; if (pk > b->pk[part]) b->pk[part] = pk;
    }
    taken_run(b, i, f0, blk_sub);
    v->nops = 0;
  }
}

/* ================================================================ the looper ==================================== */
/* A layer keeps the touches themselves: when each began and ended, and every move in between. An event is 8 bytes:
   w0 = its time in frames (24 bits) | its kind << 24, w1 = the note's number in its layer << 16 | a value.
   The loop clock is 32 bits wide and goes round; only differences are ever looked at. */
typedef struct { uint32_t w0, w1; } fp_ev;
static fp_ev EVP[FP_EV_CHUNKS][FP_EV_CHUNK] FP_BIG;
#if FP_EV_CHUNKS > 256
typedef uint16_t fp_chunk;                           /* (a piece of loop memory: its number) */
#else
typedef uint8_t fp_chunk;
#endif
static fp_chunk ch_free[FP_EV_CHUNKS]; static int ch_nfree;
enum { E_ON = 1, E_OFF, E_BEND, E_PRESS, E_SLIDE, E_GBEND, E_GPRESS, E_GSLIDE, E_GOFF };
#define EV_T(e)    ((e).w0 & 0xFFFFFFu)
#define EV_KIND(e) ((e).w0 >> 24)
#define EV_ID(e)   ((e).w1 >> 16)
#define EV_VAL(e)  ((e).w1 & 0xFFFFu)

typedef struct { int32_t start, count, cur; uint32_t cs; uint8_t open, take; uint16_t round; } lap_t;   /* cs: where the lap's present round began; round: which one it is */
typedef struct { int32_t lap0, nlaps, ev0, nev; uint32_t dens0; } take_t;   /* (dens0: the DENSITY it was recorded under) */
typedef struct {
  int state, L, ntakes, nredo, nlaps, nev, target, Lsave;
  take_t takes[FP_TAKES]; lap_t laps[FP_LAPS];
  uint32_t rec_c0, rec_base;                         /* when REC arrived, and where the layer begins in the music (latency) */
  uint32_t rec_ck, rec_bk;                           /* the same two, for the round being written */
  uint32_t top;                                      /* a moment the part's loop was at its top (its first layer's start) */
  int rec_lap;                                       /* the lap being written */
  int serial;
  uint16_t t_serial[FP_TOUCH]; uint8_t t_rec[FP_TOUCH];
  float t_last[FP_TOUCH][3], g_last[3];
  fp_chunk chunk[FP_EV_CHUNKS]; int nchunk;           /* the pieces of loop memory it holds, in order */
} part_t;
static part_t PP[FP_PARTS];
static uint32_t clk, origin, freeclk;                /* the loop clock (runs while playing); where the first loop began */
#ifdef FP_HOST
static int org_host;                                 /* the first loop was laid while a host played: where its top is in the song */
static int64_t org_song;
#endif
static int running, M, lat;
typedef struct { uint8_t on, part, note, autop, paint; float vel, bend, press, slide; } ltouch;
static ltouch LT[FP_TOUCH];

static void field_take(int pi), field_release(int pi), field_printed(int pi), field_clear(int pi);
static int fields_alive(void);

static inline fp_ev *eva(int pi, int i) { return &EVP[PP[pi].chunk[(uint32_t)i / FP_EV_CHUNK]][(uint32_t)i % FP_EV_CHUNK]; }
static int rec_open(const part_t *p) { return p->state == PS_REC || p->state == PS_DUB; }

/* ---- the pool ---- */
static void part_trim(int pi)                         /* what a part no longer needs goes back */
{
  part_t *p = &PP[pi];
  int n = p->nev;
  if (p->nredo) { const take_t *tk = &p->takes[p->ntakes + p->nredo - 1]; if (tk->ev0 + tk->nev > n) n = tk->ev0 + tk->nev; }
  int need = (n + FP_EV_CHUNK - 1) / FP_EV_CHUNK;
  while (p->nchunk > need) ch_free[ch_nfree++] = p->chunk[--p->nchunk];
}
static int pool_reclaim(void)                         /* memory is short: what could still be redone is given up */
{
  int before = ch_nfree;
  for (int i = 0; i < FP_PARTS; i++) if (PP[i].nredo) { PP[i].nredo = 0; part_trim(i); }
  return ch_nfree - before;
}
static int ev_room(int pi) { return PP[pi].nchunk * FP_EV_CHUNK - PP[pi].nev + ch_nfree * FP_EV_CHUNK; }
static int ev_full(int pi) { if (ev_room(pi) > FP_EV_CHUNK) return 0; pool_reclaim(); return ev_room(pi) <= FP_EV_CHUNK; }

static void ev_put_at(int pi, int kind, int id, int val, int32_t shift);
static void ev_put(int pi, int kind, int id, int val) { ev_put_at(pi, kind, id, val, 0); }
static void ev_put_at(int pi, int kind, int id, int val, int32_t shift)   /* shift: frames later than now (a note that needs no finger) */
{
  part_t *p = &PP[pi];
  int end = kind == E_OFF || kind == E_GOFF;
  if (!end && ev_full(pi)) return;                     /* (full: the last room is for the notes' ends) */
  if (p->nev >= p->nchunk * FP_EV_CHUNK) {
    if (!ch_nfree && !pool_reclaim()) return;
    p->chunk[p->nchunk++] = ch_free[--ch_nfree];
  }
  lap_t *lp = &p->laps[p->rec_lap];
  int32_t t = (int32_t)(clk - p->rec_ck) + shift;
  if (t < 0) t = 0; if (t > 0xFFFFFF) t = 0xFFFFFF;
  if (val < 0) val = 0; if (val > 0xFFFF) val = 0xFFFF;
  fp_ev *e = eva(pi, p->nev);
  e->w0 = (uint32_t)t | ((uint32_t)kind << 24); e->w1 = ((uint32_t)(id & 0xFFFF) << 16) | (uint32_t)val;
  p->nev++; lp->count++;
}
static inline int enc_bend(float st) { int v = (int)(st * 256.0f) + 32768; return v < 0 ? 0 : v > 65535 ? 65535 : v; }
static inline float dec_bend(int v) { return (float)(v - 32768) * (1.0f / 256.0f); }
static inline int enc_bi(float x) { int v = (int)(x * 32767.0f) + 32768; return v < 0 ? 0 : v > 65535 ? 65535 : v; }
static inline float dec_bi(int v) { return (float)(v - 32768) * (1.0f / 32767.0f); }

static void rec_touch_on(int pi, int slot)
{
  part_t *p = &PP[pi]; ltouch *t = &LT[slot];
  if (p->serial >= 0xFFF0) return;
  int id = p->serial++;
  p->t_rec[slot] = 1; p->t_serial[slot] = (uint16_t)id;
  int vel = (int)(t->vel * 255.0f); if (vel < 1) vel = 1; if (vel > 255) vel = 255;
  ev_put(pi, E_ON, id, t->note | (t->autop ? 0x80 : 0) | (vel << 8));
  if (!t->autop) {
    ev_put(pi, E_BEND, id, enc_bend(t->bend)); ev_put(pi, E_PRESS, id, (int)(t->press * 65535.0f)); ev_put(pi, E_SLIDE, id, enc_bi(t->slide));
    p->t_last[slot][0] = t->bend; p->t_last[slot][1] = t->press; p->t_last[slot][2] = t->slide;
  }
}

/* where a lap stands on the clock now: which round, and which of its events comes next */
static void lap_seek(const part_t *p, lap_t *lp, int pi)
{
  lp->cur = 0;
  if (!p->L || !lp->count) return;
  uint32_t base = lp->cs - (uint32_t)p->L;
  int32_t rel = (int32_t)(clk - base), n = rel > 0 ? rel / p->L : 0;
  if (n < 1) n = 1;
  int32_t rem = rel - n * p->L;
  int cur = 0;
  if (rem > 0) {
    int lo = 0, hi = lp->count;
    while (lo < hi) { int mid = (lo + hi) >> 1; if ((int32_t)EV_T(*eva(pi, lp->start + mid)) < rem) lo = mid + 1; else hi = mid; }
    cur = lo;
    if (cur >= lp->count) { cur = 0; n++; }
  }
  lp->cur = cur; lp->cs = base + (uint32_t)n * (uint32_t)p->L; lp->round = (uint16_t)n;
}

static int any_loop(void) { for (int i = 0; i < FP_PARTS; i++) if (PP[i].L) return 1; return 0; }

static void rec_start(int pi)
{
  part_t *p = &PP[pi];
  if (p->nredo) { p->nredo = 0; part_trim(pi); }
  if (p->ntakes >= FP_TAKES || p->nlaps >= FP_LAPS || ev_full(pi)) return;
  if (!running) running = 1;
  uint32_t back = 0;                                 /* a host plays: a first loop begins on the bar REC came in */
  if (!M && fp_prm.host_on && fp_prm.host_pre > 0 && fp_prm.host_pre < (int32_t)(16 * beat_len)) back = (uint32_t)fp_prm.host_pre;
#ifdef FP_HOST
  if (!M) { org_host = fp_prm.host_on; org_song = fp_prm.host_pos - (int64_t)back; }
#endif
  if (!M) origin = clk - back;
  take_t *tk = &p->takes[p->ntakes];
  tk->lap0 = p->nlaps; tk->nlaps = 1; tk->ev0 = p->nev; tk->nev = 0;
  tk->dens0 = PR[pi].dens < 4096u ? 4096u : PR[pi].dens;
  lap_t *lp = &p->laps[p->nlaps];
  p->rec_c0 = p->rec_ck = clk - back; p->rec_base = p->rec_bk = clk - back - (uint32_t)(M ? lat : 0); p->rec_lap = p->nlaps;
  lp->start = p->nev; lp->count = 0; lp->cur = 0; lp->open = 1; lp->take = (uint8_t)p->ntakes; lp->cs = p->rec_base + (uint32_t)p->L; lp->round = 0;
  p->nlaps++; p->ntakes++;
  field_take(pi);
  p->serial = 0; p->target = 0;
  for (int i = 0; i < FP_TOUCH; i++) p->t_rec[i] = 0;
  p->g_last[0] = p->g_last[1] = p->g_last[2] = -99;
  p->state = p->L ? PS_DUB : PS_REC;
  for (int i = 0; i < FP_TOUCH; i++) if (LT[i].on && LT[i].part == pi) rec_touch_on(pi, i);   /* what is held already belongs to it */
}

static void rec_release_touches(int pi)                /* a layer ends: what is still held ends in it too */
{
  part_t *p = &PP[pi];
  for (int i = 0; i < FP_TOUCH; i++) if (p->t_rec[i]) { ev_put(pi, E_OFF, p->t_serial[i], 32768); p->t_rec[i] = 0; }
  field_release(pi);
  if (gon[pi][G_LIVE]) ev_put(pi, E_GOFF, 0xFFFF, 0);
}

static void rec_stop(int pi);
static void rec_finalize(int pi, int L)                /* the first layer of a part gets its length */
{
  part_t *p = &PP[pi];
  take_t *tk = &p->takes[p->ntakes - 1];
  rec_release_touches(pi);
  if (L < 64) L = 64;
  /* events past the end belong to the next time round: laps of their own */
  lap_t *lp = &p->laps[tk->lap0];
  int n0 = lp->start, n1 = p->nev, i = n0, k = 0;
  lp->count = 0; lp->open = 0; lp->cs = p->rec_base + (uint32_t)L; lp->cur = 0; lp->round = 0;
  for (; i < n1; i++) {
    fp_ev *e = eva(pi, i);
    uint32_t t = EV_T(*e); int kk = (int)(t / (uint32_t)L);
    if (kk != k) {
      if (p->nlaps >= FP_LAPS) { p->nev = i; break; }
      k = kk; lp = &p->laps[p->nlaps++]; tk->nlaps++;
      lp->start = i; lp->count = 0; lp->open = 0; lp->take = (uint8_t)(p->ntakes - 1); lp->cs = p->rec_base + (uint32_t)(k + 1) * (uint32_t)L; lp->cur = 0; lp->round = 0;
    }
    e->w0 = (e->w0 & 0xFF000000u) | (t - (uint32_t)k * (uint32_t)L);
    lp->count++;
  }
  tk->nev = p->nev - tk->ev0;
  p->L = L; p->Lsave = L; p->target = 0; p->top = p->rec_base;
  if (!M) {
    M = L; origin = p->rec_c0;
    for (int j = 0; j < FP_PARTS; j++) {
      if (j != pi && PP[j].nredo) { PP[j].nredo = 0; part_trim(j); }
      /* a first layer that waits for its bars (it began over a field) while this one set the length: it is cut to
         this length, or 2, 4, 8 times it, as any part's first layer is now. Else the two loops drift apart */
      if (j != pi && PP[j].state == PS_REC && PP[j].target && PP[j].target % M && M % PP[j].target) { PP[j].target = 0; rec_stop(j); }
    }
  }
  for (int j = tk->lap0; j < tk->lap0 + tk->nlaps; j++) lap_seek(p, &p->laps[j], pi);
  p->state = PS_PLAY;
  part_trim(pi);
  field_printed(pi);
  if (fp_prm.after) rec_start(pi);
}

static void rec_stop(int pi)
{
  part_t *p = &PP[pi];
  if (p->state == PS_DUB) {
    take_t *tk = &p->takes[p->ntakes - 1];
    rec_release_touches(pi);
    p->laps[p->rec_lap].open = 0; tk->nev = p->nev - tk->ev0;
    p->state = PS_PLAY;
    if (!tk->nev) { p->ntakes--; p->nlaps = tk->lap0; p->nev = tk->ev0; part_trim(pi); }   /* nothing was played: no layer */
    field_printed(pi);
    return;
  }
  if (p->state != PS_REC || p->target) return;
  int32_t D = (int32_t)(clk - p->rec_c0);
  if (!M && (fields_alive() || fp_prm.host_on)) {     /* a field plays, or a host: the first loop is 1, 2, 4 or 8 bars of its tempo */
    float bar = 4.0f * beat_len; int mult = 1; float best = 1e30f;   /* (a host's beat is no whole number of frames) */
    for (int m = 1; m <= 8; m *= 2) { float e = f_abs(bar * (float)m - (float)D); if (e < best) { best = e; mult = m; } }
    int L = (int)(bar * (float)mult + 0.5f);
    if (D >= L) rec_finalize(pi, L); else p->target = L;
  } else if (!M) {
    int minl = (int)(SR * 0.25f);
    if (D < minl) D = minl; if (D > 0xFFFFF0) D = 0xFFFFF0;
    rec_finalize(pi, (int)D);
  } else {                                           /* a part's own loop: as long as the first, or 2, 4, 8 times it */
    int mult = 1; float best = 1e30f;
    for (int m = 1; m <= 8; m *= 2) { float e = f_abs((float)M * (float)m - (float)D); if (e < best && (uint32_t)M * (uint32_t)m < 0xFFFFF0u) { best = e; mult = m; } }
    int L = M * mult;
    if (D >= L) rec_finalize(pi, L); else p->target = L;
  }
}

static void part_clear(int pi)
{
  part_t *p = &PP[pi];
  voices_off_where(pi, -1, 1);
  p->state = PS_EMPTY; p->L = 0; p->ntakes = 0; p->nredo = 0; p->nlaps = 0; p->nev = 0; p->target = 0;
  part_trim(pi);
  field_clear(pi);
  for (int i = 0; i < FP_TOUCH; i++) p->t_rec[i] = 0;
  for (int k = 0; k < FP_TAKES; k++) gon[pi][k] = 0;
  if (!any_loop()) { int rec = 0; for (int i = 0; i < FP_PARTS; i++) rec |= PP[i].state == PS_REC; if (!rec) { M = 0; } }
}

static void part_undo(int pi)
{
  part_t *p = &PP[pi];
  if (!p->ntakes) return;
  take_t *tk = &p->takes[p->ntakes - 1];
  int open = rec_open(p);
  voices_off_where(pi, p->ntakes - 1, 1); gon[pi][p->ntakes - 1] = 0;
  if (open) { for (int i = 0; i < FP_TOUCH; i++) p->t_rec[i] = 0; p->target = 0; }
  else tk->nev = p->nev - tk->ev0;
  p->ntakes--; p->nlaps = tk->lap0; p->nev = tk->ev0;
  p->nredo = open ? 0 : p->nredo + 1;
  if (!p->nredo) part_trim(pi);
  if (!p->ntakes) { p->state = PS_EMPTY; p->L = 0; if (!any_loop()) M = 0; }
  else p->state = PS_PLAY;
}
static void part_redo(int pi)
{
  part_t *p = &PP[pi];
  if (!p->nredo || rec_open(p) || p->ntakes >= FP_TAKES) return;
  if (!p->L) {
    if (M && p->Lsave % M) { p->nredo = 0; part_trim(pi); return; }
    p->L = p->Lsave;
    if (!M) { M = p->L; origin = p->top + (clk - p->top) / (uint32_t)M * (uint32_t)M; }   /* (the clock goes on from where its loop is) */
  }
  take_t *tk = &p->takes[p->ntakes];
  p->ntakes++; p->nredo--; p->nlaps = tk->lap0 + tk->nlaps; p->nev = tk->ev0 + tk->nev;
  for (int j = tk->lap0; j < tk->lap0 + tk->nlaps; j++) { p->laps[j].open = 0; lap_seek(p, &p->laps[j], pi); }
  p->state = PS_PLAY;
}

static void stop_all(void)
{
  for (int i = 0; i < FP_PARTS; i++) {
    part_t *p = &PP[i];
    if (p->state == PS_REC) { if (p->target) rec_finalize(i, p->target); else rec_stop(i); if (p->state == PS_REC && p->target) rec_finalize(i, p->target); }
    if (p->state == PS_DUB) rec_stop(i);
  }
  running = 0;
  voices_off_where(-1, -1, 1);
  for (int i = 0; i < FP_PARTS; i++) for (int k = 0; k < FP_TAKES; k++) gon[i][k] = 0;
}
static void play_from(uint32_t off);
static void play_all(void) { play_from(0); }          /* every loop from its top */
static void play_host(void)                          /* the host starts (or jumps): every loop where the song is */
{
#ifdef FP_HOST                                       /* (the VIBE's: the FM-1 has no host, and no 64-bit division) */
  int Lmax = 0; for (int i = 0; i < FP_PARTS; i++) if (PP[i].L > Lmax) Lmax = PP[i].L;
  if (!org_host || !Lmax) { play_from(0); return; }
  int64_t d = (fp_prm.host_pos - org_song) % (int64_t)Lmax; if (d < 0) d += Lmax;
  play_from((uint32_t)d);
#else
  play_from(0);
#endif
}
static void play_from(uint32_t off)
{
  int Lmax = 0;
  for (int i = 0; i < FP_PARTS; i++) { if (PP[i].state == PS_REC && !PP[i].target) rec_stop(i); if (PP[i].L > Lmax) Lmax = PP[i].L; }
  running = 1;
  if (!Lmax) return;
  voices_off_where(-1, -1, 1);
  int32_t rel = (int32_t)(clk - origin), n = (rel > 0 ? rel / Lmax : 0) + 1;
  clk = origin + (uint32_t)n * (uint32_t)Lmax + off;
  for (int i = 0; i < FP_PARTS; i++) {
    part_t *p = &PP[i];
    if (rec_open(p)) continue;
    for (int j = 0; j < p->nlaps; j++) lap_seek(p, &p->laps[j], i);
  }
}

#ifndef FP_HOST                                      /* (the FM-1's: the VIBE's host keeps its own state) */
/* ---- keeping the loops (fpm_engine.h): a header, then each part with a layer: its length and its top, its layers,
   its laps (where each sits against the first loop's start) and its touches as they are in memory ---- */
static void tempo_set(void);
#define KEEP_MAGIC 0x4B504631u                       /* "1FPK" */
#define KEEP_VER 1u                                  /* the events' format and these records: another one is not read */
typedef struct { uint32_t magic, ver, M, parts; } keep_head;                  /* parts: bit i = part i follows */
typedef struct { int32_t L, ntakes, nlaps, nev; uint32_t top; } keep_part;   /* top: from the first loop's start, < L */
typedef struct { int32_t start, count; uint32_t at, take; } keep_lap;        /* at: its round's start, from there, < L */
static uint32_t keep_phase(uint32_t t, int32_t L) { int32_t d = (int32_t)(t - origin) % L; return (uint32_t)(d < 0 ? d + L : d); }
static int keep_has(int pi) { return PP[pi].ntakes > 0 && PP[pi].L > 0 && !rec_open(&PP[pi]); }
/* the kept bytes as pieces: piece k of part pi (0 its record, 1 its layers, 2 its laps, 3.. its events a chunk each);
   a record that is made, not in memory, goes through tmp */
static int keep_piece(int pi, int k, const uint8_t **src, uint8_t *tmp)
{
  const part_t *p = &PP[pi];
  if (k == 0) {
    keep_part *r = (keep_part *)(void *)tmp;
    r->L = p->L; r->ntakes = p->ntakes; r->nlaps = p->nlaps; r->nev = p->nev; r->top = keep_phase(p->top, p->L);
    *src = tmp; return (int)sizeof *r;
  }
  if (k == 1) { *src = (const uint8_t *)p->takes; return p->ntakes * (int)sizeof(take_t); }
  if (k == 2) return p->nlaps * (int)sizeof(keep_lap);                  /* (made a lap at a time: keep_read) */
  int c = k - 3, n = p->nev - c * FP_EV_CHUNK;
  if (c < 0 || n <= 0) return -1;
  *src = (const uint8_t *)EVP[p->chunk[c]];
  return (n > FP_EV_CHUNK ? FP_EV_CHUNK : n) * (int)sizeof(fp_ev);
}
int fp_keep_size(void)
{
  int n = (int)sizeof(keep_head);
  for (int i = 0; i < FP_PARTS; i++)
    if (keep_has(i)) n += (int)sizeof(keep_part) + PP[i].ntakes * (int)sizeof(take_t) + PP[i].nlaps * (int)sizeof(keep_lap) + PP[i].nev * (int)sizeof(fp_ev);
  return n;
}
int fp_keep_read(uint32_t off, uint8_t *dst, int n)
{
  union { keep_head h; keep_part r; keep_lap l; uint32_t w[8]; } u;
  uint32_t at = 0; int got = 0;
  keep_head h = { KEEP_MAGIC, KEEP_VER, (uint32_t)M, 0 };
  for (int i = 0; i < FP_PARTS; i++) if (keep_has(i)) h.parts |= 1u << i;
#define KEEP_COPY(SRC, LEN) do { const uint8_t *s_ = (const uint8_t *)(SRC); uint32_t l_ = (uint32_t)(LEN);              \
    if (off < at + l_ && got < n) { uint32_t a_ = off > at ? off - at : 0; while (a_ < l_ && got < n) dst[got++] = s_[a_++]; off = at + a_; } \
    at += l_; } while (0)
  KEEP_COPY(&h, sizeof h);
  for (int i = 0; i < FP_PARTS && got < n; i++) {
    if (!(h.parts >> i & 1u)) continue;
    const part_t *p = &PP[i];
    for (int k = 0; got < n; k++) {
      const uint8_t *src = 0; int len;
      if (k == 2) {                                  /* the laps, a record each */
        for (int j = 0; j < p->nlaps && got < n; j++) {
          const lap_t *lp = &p->laps[j];
          u.l.start = lp->start; u.l.count = lp->count; u.l.at = keep_phase(lp->cs, p->L); u.l.take = lp->take;
          KEEP_COPY(&u.l, sizeof u.l);
        }
        continue;
      }
      len = keep_piece(i, k, &src, (uint8_t *)&u);
      if (len < 0) break;
      if (len) KEEP_COPY(src, len);
    }
  }
#undef KEEP_COPY
  return got;
}
int fp_keep_load(const uint8_t *src, int n)
{
  keep_head h; int at = (int)sizeof h, ok = 1;
  for (int i = 0; i < FP_PARTS; i++) part_clear(i);
  M = 0; running = 0;                                /* (they come back stopped: PLAY plays them) */
  voices_off_where(-1, -1, 1);
  if (n < at) return 0;
  memcpy(&h, src, sizeof h);
  if (h.magic != KEEP_MAGIC || h.ver != KEEP_VER || h.parts > 15u || (h.parts && (h.M < 64u || h.M > 0xFFFFF0u))) return 0;
  origin = clk;
  for (int i = 0; i < FP_PARTS && ok; i++) {
    if (!(h.parts >> i & 1u)) continue;
    part_t *p = &PP[i]; keep_part r;
    if (at + (int)sizeof r > n) { ok = 0; break; }
    memcpy(&r, src + at, sizeof r); at += (int)sizeof r;
    int need = (r.nev + FP_EV_CHUNK - 1) / FP_EV_CHUNK;
    if (r.L < (int32_t)h.M || r.L > 0xFFFFF0 || r.L % (int32_t)h.M || r.ntakes < 1 || r.ntakes > FP_TAKES || r.nlaps < 1 || r.nlaps > FP_LAPS
        || r.nev < 0 || r.nev > FP_EVMAX || need > ch_nfree || r.top >= (uint32_t)r.L
        || at + r.ntakes * (int)sizeof(take_t) + r.nlaps * (int)sizeof(keep_lap) + r.nev * (int)sizeof(fp_ev) > n) { ok = 0; break; }
    memcpy(p->takes, src + at, (size_t)r.ntakes * sizeof(take_t)); at += r.ntakes * (int)sizeof(take_t);
    for (int t = 0; t < r.ntakes; t++) {
      const take_t *tk = &p->takes[t];
      if (tk->lap0 < 0 || tk->nlaps < 1 || tk->lap0 + tk->nlaps > r.nlaps || tk->ev0 < 0 || tk->nev < 0 || tk->ev0 + tk->nev > r.nev) ok = 0;
    }
    for (int j = 0; j < r.nlaps; j++) {
      keep_lap l; lap_t *lp = &p->laps[j];
      memcpy(&l, src + at, sizeof l); at += (int)sizeof l;
      if (l.start < 0 || l.count < 0 || l.start + l.count > r.nev || l.at >= (uint32_t)r.L || l.take >= (uint32_t)r.ntakes) ok = 0;
      lp->start = l.start; lp->count = l.count; lp->cur = 0; lp->open = 0; lp->take = (uint8_t)l.take; lp->round = 0;
      lp->cs = origin + l.at;                        /* (its round's start, before the clock: play finds the round) */
    }
    if (!ok) break;
    for (int c = 0; c < need; c++) p->chunk[p->nchunk++] = ch_free[--ch_nfree];
    for (int e = 0; e < r.nev; e++) { memcpy(eva(i, e), src + at, sizeof(fp_ev)); at += (int)sizeof(fp_ev); }
    p->L = p->Lsave = r.L; p->ntakes = r.ntakes; p->nlaps = r.nlaps; p->nev = r.nev; p->nredo = 0; p->target = 0;
    p->top = origin + r.top - (uint32_t)r.L;         /* (a loop before the clock, as a top always is: fp_block_end keeps it up) */
    p->serial = 0; p->state = PS_PLAY;
  }
  if (ok && h.parts) M = (int)h.M;
  if (!ok) { for (int i = 0; i < FP_PARTS; i++) part_clear(i); M = 0; return 0; }
  tempo_set();
  return 1;
}
#endif

/* a lap boundary while a layer is written; a first layer that waits for its length */
static void rec_tick(void)
{
  for (int i = 0; i < FP_PARTS; i++) {
    part_t *p = &PP[i];
    if (p->state == PS_REC) {
      int32_t D = (int32_t)(clk - p->rec_c0);
      if (p->target && D >= p->target) rec_finalize(i, p->target);
      else if (D > 0xFFFF00 || ev_full(i)) { if (!M) rec_finalize(i, (int)(D > 0xFFFF00 ? 0xFFFF00 : D)); else if (!p->target) rec_stop(i); }
    } else if (p->state == PS_DUB) {
      if (ev_full(i)) { rec_stop(i); continue; }   /* the memory is full: the layer ends here */
      if ((int32_t)(clk - p->rec_ck) >= p->L) {
        take_t *tk = &p->takes[p->ntakes - 1];
        p->rec_ck += (uint32_t)p->L; p->rec_bk += (uint32_t)p->L;
        if (!p->laps[p->rec_lap].count) {              /* nothing played this time round: the same lap waits on */
          p->laps[p->rec_lap].cs = p->rec_bk + (uint32_t)p->L;
          continue;
        }
        p->laps[p->rec_lap].open = 0;
        if (p->nlaps >= FP_LAPS) { p->rec_ck -= (uint32_t)p->L; p->rec_bk -= (uint32_t)p->L; rec_stop(i); continue; }
        lap_t *lp = &p->laps[p->nlaps];
        lp->start = p->nev; lp->count = 0; lp->cur = 0; lp->open = 1; lp->take = (uint8_t)(p->ntakes - 1); lp->round = 0;
        lp->cs = p->rec_bk + (uint32_t)p->L;
        p->rec_lap = p->nlaps; p->nlaps++; tk->nlaps++;
      }
    }
  }
}

/* The variation a note or a step is in. At DRIFT 0 there is one, 0: the same dice every time round. Above it a share
   of them (DRIFT's) takes the dice of the round instead, and a round's dice stay for `hold` rounds: a change that is
   heard again is part of the music. The rest stay as they are at 0, so what wanders stays near what it was. */
static uint32_t dice_now(const partprm *p, uint32_t lane, uint32_t round, uint32_t i)
{
  if (!p->dp) return 0;
  uint32_t v = 1u + dice_var(round, (uint32_t)p->hold);
  return dice_hit(lane ^ 0x44524946u, v, i, p->dp) ? v : 0;
}
static void loop_emit(int pi, int take, const lap_t *lp, const fp_ev *e, int muted)
{
  uint32_t own = OWN_LOOP | ((uint32_t)pi << 28) | ((uint32_t)take << 20) | EV_ID(*e);
  int val = (int)EV_VAL(*e);
  switch (EV_KIND(*e)) {
  case E_ON: {
    const partprm *p = &PR[pi];
    float vel = (float)(val >> 8) * (1.0f / 255.0f);
    if (muted) break;
    /* DENSITY: which notes sound this time round, counted from the DENSITY the layer was recorded under (what was
       played with the knob there plays back in full with the knob there); DRIFT: how hard */
    uint32_t d0 = PP[pi].takes[take].dens0, dens = p->dens >= d0 ? 65536u : (p->dens << 16) / d0;
    if (dens < 65536u || p->dp) {
      uint32_t lane = dice_lane(p->seed, 0x4C4F4F50u + (uint32_t)take), id = EV_ID(*e), var = dice_now(p, lane, lp->round, id);
      uint32_t place = (dice_u16(lane, var, id) >> 1) + (uint32_t)(255 - (val >> 8)) * 128u;   /* half dice, half strike: the soft ones go first */
      if (place >= dens) break;
      if (var) { vel *= 1.0f + p->drift * 0.6f * ((float)dice_u16(lane ^ 0x56454C30u, var, id) * (1.0f / 32768.0f) - 1.0f); if (vel > 1) vel = 1; }
    }
    voice_on(own, take, pi, val & 0x7F, vel, (val >> 7) & 1);
    break; }
  case E_OFF: voice_off(own, (float)val * (1.0f / 65535.0f)); break;
  case E_BEND: voice_move(own, 0, dec_bend(val)); break;
  case E_PRESS: voice_move(own, 1, (float)val * (1.0f / 65535.0f)); break;
  case E_SLIDE: voice_move(own, 2, dec_bi(val)); break;
  case E_GBEND: group_move(pi, take, 0, dec_bend(val)); break;
  case E_GPRESS: group_move(pi, take, 1, (float)val * (1.0f / 65535.0f)); break;
  case E_GSLIDE: group_move(pi, take, 2, dec_bi(val)); break;
  case E_GOFF: group_move(pi, take, 3, 0); break;
  }
}

static void loops_play(int n)
{
  for (int pi = 0; pi < FP_PARTS; pi++) {
    part_t *p = &PP[pi];
    if (!p->L) continue;
    int muted = PR[pi].mute;
    for (int j = 0; j < p->nlaps; j++) {
      lap_t *lp = &p->laps[j];
      if (!lp->count) continue;
      for (int guard = 0; guard < 512; guard++) {
        if (lp->cur >= lp->count) { if (lp->open) break; lp->cur = 0; lp->cs += (uint32_t)p->L; lp->round++; }
        const fp_ev *e = eva(pi, lp->start + lp->cur);
        if ((int32_t)(lp->cs + EV_T(*e) - (clk + (uint32_t)n)) >= 0) break;
        loop_emit(pi, lp->take, lp, e, muted);
        lp->cur++;
      }
    }
  }
}

/* ================================================================ the fields ==================================== */
/* A part's field is the notes that were painted into it, each as heavy as it was pressed. The field plays on by
   itself, a step at a time: by dice whether the step sounds (DENSITY: the beats come in first), by dice which note,
   each as likely as it is heavy. Paint fades unless it is told to stay, and the notes get softer as it goes. The dice
   are worked out from the part's dice number, the phrase's variation and the step, never drawn: the same paint under
   the same number is the same phrase every time round, and DRIFT is how much of it may change, and how often.
   A layer that is recorded while the field plays writes its notes down like a finger's, and takes the field's place.
   The field listens, too (dicebox's ear, db_ear.h): the notes as they were painted one after another are a little
   take of the player's, and the more of a line was played into it, the more often the field picks its next note the
   way the player went on from the notes it has just played, rather than by weight alone. A chord struck all at once
   has no order, and is picked from by weight as before. */
#define F_SLOTS 2                                    /* notes of a field that may sound at once */
#define F_SEQ 32                                     /* the painted notes in the order they came, the newest last */
#define F_TOGETHER 1764                              /* frames: notes struck closer than 40 ms are a chord, not a line */
typedef struct { uint8_t on, rec, note; uint16_t serial; int32_t left; } fslot;
typedef struct {
  int n; uint8_t note[FP_FIELD], held[FP_FIELD]; float w[FP_FIELD];   /* its notes, the lowest first */
  int32_t k; uint32_t cyc;                           /* the step it is on */
  int steps; uint8_t printed;                        /* a layer being recorded has its notes */
  fslot s[F_SLOTS];
  uint8_t seq[F_SEQ], sp[F_SEQ], sq[F_SEQ], sn;      /* the painted notes in order; where each fell (0 off the beat, 1 a beat,
                                                        2 a bar's first); 1 when it came after the one before, not with it */
  uint32_t st, ecyc;                                 /* when the last was painted; the phrase the ear's line is in */
  ear_hist eh;                                       /* what the field has just played */
} field_t;
static field_t FD[FP_PARTS];
const char *const FP_RATE_NAME[FP_RATES] = { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" };
const char *const FP_STAY_NAME[FP_STAYS] = { "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS", "ALWAYS" };
static const uint8_t F_SPB[FP_RATES] = { 1, 2, 3, 4, 6, 8 };       /* steps a beat */
static const uint8_t F_BARS[FP_STAYS] = { 1, 2, 4, 8, 16, 0 };
static uint32_t ph_len, ph_pos, ph_cyc; static int ph_beats;      /* the phrase the dice count in, and where the block is in it */

static int fields_alive(void) { for (int i = 0; i < FP_PARTS; i++) if (FD[i].n) return 1; return 0; }
static void field_cut(field_t *f, int i)
{
  for (; i < f->n - 1; i++) { f->note[i] = f->note[i + 1]; f->w[i] = f->w[i + 1]; f->held[i] = f->held[i + 1]; }
  f->n--;
}
static int field_paint(int pi, int note, float w)      /* -> the note's place in the field */
{
  field_t *f = &FD[pi];
  int i = 0;
  while (i < f->n && f->note[i] != note) i++;
  if (i >= f->n) {
    if (f->n >= FP_FIELD) { int l = 0; for (int j = 1; j < f->n; j++) if (f->w[j] < f->w[l]) l = j; field_cut(f, l); }   /* full: the lightest gives way */
    for (i = f->n; i > 0 && f->note[i - 1] > note; i--) { f->note[i] = f->note[i - 1]; f->w[i] = f->w[i - 1]; f->held[i] = f->held[i - 1]; }
    f->note[i] = (uint8_t)note; f->w[i] = 0; f->held[i] = 0; f->n++;
  }
  if (w > f->w[i]) f->w[i] = w > 1.0f ? 1.0f : w;
  return i;
}
static int32_t field_shift(int pi) { return (int32_t)(PP[pi].rec_ck - PP[pi].rec_bk); }   /* (a layer is laid earlier by what a finger is late: a field's note is not late) */
static void field_off(int pi, int si)
{
  fslot *x = &FD[pi].s[si];
  if (!x->on) return;
  x->on = 0;
  voice_off(OWN_FIELD | ((uint32_t)pi << 8) | (uint32_t)si, 0.5f);
  if (x->rec) { x->rec = 0; ev_put_at(pi, E_OFF, x->serial, 32768, field_shift(pi)); }
}
static void field_quiet(int pi) { for (int i = 0; i < F_SLOTS; i++) field_off(pi, i); FD[pi].k = -1; }
static void field_take(int pi) { FD[pi].printed = 0; for (int i = 0; i < F_SLOTS; i++) FD[pi].s[i].rec = 0; }   /* a layer begins */
static void field_release(int pi)                      /* a layer ends: the field's note that still sounds ends in it too */
{
  for (int i = 0; i < F_SLOTS; i++) { fslot *x = &FD[pi].s[i]; if (x->rec) { x->rec = 0; ev_put_at(pi, E_OFF, x->serial, 32768, field_shift(pi)); } }
}
static void field_clear(int pi) { field_quiet(pi); FD[pi].n = 0; FD[pi].printed = 0; FD[pi].sn = 0; }

/* a touch that paints has begun: its note joins the line of notes as painted, with where it fell in the step */
static void field_heard(int pi, int note)
{
  field_t *f = &FD[pi];
  if (f->sn >= F_SEQ) {                              /* full: the oldest goes */
    for (int j = 1; j < F_SEQ; j++) { f->seq[j - 1] = f->seq[j]; f->sp[j - 1] = f->sp[j]; f->sq[j - 1] = f->sq[j]; }
    f->sn = F_SEQ - 1;
  }
  int cls = 0, S = f->steps, spb = F_SPB[PR[pi].rate];
  if (S > 0 && ph_len) {
    int k = (int)((float)ph_pos / (float)ph_len * (float)S + 0.5f) % S;
    cls = k % spb ? 0 : (k / spb) & 3 ? 1 : 2;
  }
  f->seq[f->sn] = (uint8_t)note; f->sp[f->sn] = (uint8_t)cls;
  f->sq[f->sn] = f->sn && freeclk - f->st >= F_TOGETHER;
  f->sn++; f->st = freeclk;
}
/* how much of a line the field has heard: the steps from one note to another that were played one after the other */
static uint32_t field_lineness(const field_t *f)
{
  int n = 0;
  for (int j = 1; j < f->sn; j++) n += f->sq[j] && f->seq[j] != f->seq[j - 1];
  return n >= 6 ? 65536u : (uint32_t)n * 10923u;  /* six steps or more: always listened to */
}
typedef struct { const field_t *f; int cls; } field_fitq;
/* how well a painted note fits the step: not at all once it has faded from the field; the heavier the better; twice
   as well where it was painted on the same kind of step */
static uint32_t field_fit(void *x, int j)
{
  const field_fitq *q = (const field_fitq *)x; const field_t *f = q->f;
  int i = 0;
  while (i < f->n && f->note[i] != f->seq[j]) i++;
  if (i >= f->n) return 0;
  uint32_t w = 8u + (uint32_t)(f->w[i] * 56.0f);
  return f->sp[j] == q->cls ? w * 2u : w;
}
static void field_printed(int pi) { if (FD[pi].printed) field_clear(pi); }   /* the layer has its notes: the loop goes on in the field's place */

/* A step's place in the order the steps come in as DENSITY rises: a bar's first beat is the surest, then the beats,
   then the halves between them, then the rest; within each, the dice. */
static uint32_t field_place(const partprm *p, uint32_t lane, uint32_t cyc, int k, int spb)
{
  uint32_t place = dice_u16(lane, dice_now(p, lane, cyc, (uint32_t)k), (uint32_t)k);
  int sub = k % spb, beat = k / spb;
  return sub ? (sub * 2 == spb ? place - (place >> 2) : place) : (beat & 3) ? place >> 1 : place >> 2;
}
static void field_step(int pi, int k, uint32_t cyc, float step_len)
{
  field_t *f = &FD[pi]; const partprm *p = &PR[pi]; part_t *pp = &PP[pi];
  if (!f->n || p->mute) return;
  if (f->ecyc != cyc) {                              /* a phrase begins: the line starts from what the player played last */
    ear_corpus ec = { f->seq, 1, f->sn, 1 };
    ear_prime(&f->eh, &ec, 0); f->ecyc = cyc;
  }
  uint32_t lane = dice_lane(p->seed, 0x4649454Cu), var = dice_now(p, lane, cyc, (uint32_t)k);
  int spb = F_SPB[p->rate], sub = k % spb, beat = k / spb;
  /* does the step sound? DENSITY is the share of the steps that do, to the note: of the two bars the step is in (of
     the whole phrase, when it is no longer than four), the ones that come first in the order */
  if (p->dens < 65536u) {
    int S = f->steps, w = ph_beats <= 16 ? S : 8 * spb, k0 = k - k % w, k1 = k0 + w > S ? S : k0 + w;
    int want = (int)(((uint32_t)(k1 - k0) * p->dens + 32768u) >> 16), before = 0;
    uint32_t mine = field_place(p, lane, cyc, k, spb);
    for (int j = k0; j < k1 && before < want; j++) {
      if (j == k) continue;
      uint32_t o = field_place(p, lane, cyc, j, spb);
      if (o < mine || (o == mine && j < k)) before++;
    }
    if (before >= want) return;
  }
  /* which note: the way the player went on from what the field has just played, or each as likely as it is heavy */
  float W = 0;
  for (int i = 0; i < f->n; i++) W += f->w[i];
  if (W < 0.01f) return;
  int c = -1;
  ear_corpus ec = { f->seq, 1, f->sn, 1 };
  if (f->sn >= 2 && dice_hit(lane ^ 0x4541522Bu, var, (uint32_t)k, field_lineness(f))) {
    field_fitq fq = { f, sub ? 0 : (beat & 3) ? 1 : 2 };
    ear_ask q = { lane ^ 0x45415230u, var, (uint32_t)k, var ? 45000u : 22000u, -1, field_fit, &fq };
    int j = ear_pick(&ec, &f->eh, &q);
    if (j >= 0) for (c = 0; c < f->n - 1 && f->note[c] != f->seq[j]; c++) {}
  }
  if (c < 0) {
    float r = (float)dice_u16(lane ^ 0x4E4F5445u, var, (uint32_t)k) * (1.0f / 65536.0f) * W;
    c = 0;
    while (c < f->n - 1 && r >= f->w[c]) { r -= f->w[c]; c++; }
  }
  ear_hear(&f->eh, f->note[c]);
  float acc = sub ? 0.0f : (beat & 3) ? 0.5f : 1.0f;
  float vel = (0.42f + 0.3f * acc) * (0.45f + 0.55f * f->w[c]) + ((float)dice_u16(lane ^ 0x56454C30u, var, (uint32_t)k) * (1.0f / 65536.0f) - 0.5f) * 0.14f;
  vel = f_clamp(vel, 0.05f, 1.0f);
  int tie = dice_hit(lane ^ 0x54494521u, var, (uint32_t)k, 14000u);   /* about one in five is held into the next step: a slide, or two notes at once */
  int si = 0;
  if (f->s[0].on) si = !f->s[1].on ? 1 : f->s[0].left <= f->s[1].left ? 0 : 1;
  field_off(pi, si);
  fslot *x = &f->s[si];
  x->on = 1; x->note = f->note[c]; x->left = (int32_t)(step_len * (tie ? 1.92f : 0.8f)); x->rec = 0;
  voice_on(OWN_FIELD | ((uint32_t)pi << 8) | (uint32_t)si, G_LIVE, pi, x->note, vel, 1);
  if (rec_open(pp) && pp->serial < 0xFFF0 && !ev_full(pi)) {          /* a layer is being recorded: it writes the note down */
    int v8 = (int)(vel * 255.0f); if (v8 < 1) v8 = 1; if (v8 > 255) v8 = 255;
    x->serial = (uint16_t)pp->serial++; x->rec = 1; f->printed = 1;
    ev_put_at(pi, E_ON, x->serial, x->note | 0x80 | (v8 << 8), field_shift(pi));
  }
}

/* one step of the block (FP_SUB frames): notes that have had their time end, and a field whose step has come plays it */
static void fields_play(void)
{
  float at = (float)ph_pos / (float)ph_len;
  for (int pi = 0; pi < FP_PARTS; pi++) {
    field_t *f = &FD[pi];
    for (int i = 0; i < F_SLOTS; i++) if (f->s[i].on && (f->s[i].left -= FP_SUB) <= 0) field_off(pi, i);
    int S = ph_beats * F_SPB[PR[pi].rate], k = (int)(at * (float)S);
    if (k >= S) k = S - 1;
    f->steps = S;
    if (!f->n) { f->k = k; f->cyc = ph_cyc; continue; }                /* (the first paint waits for the next step) */
    if (k != f->k || ph_cyc != f->cyc) { f->k = k; f->cyc = ph_cyc; field_step(pi, k, ph_cyc, (float)ph_len / (float)S); }
  }
  ph_pos += FP_SUB; if (ph_pos >= ph_len) { ph_pos -= ph_len; ph_cyc++; }
}

/* once a block: a touch that paints keeps its note in the field, and leaning on it makes it heavier; the rest fades */
static void fields_tend(int frames, int clock_runs)
{
  for (int s = 0; s < FP_TOUCH; s++) {
    const ltouch *t = &LT[s];
    if (!t->on || !t->paint) continue;
    field_t *f = &FD[t->part];
    int i = field_paint(t->part, t->note, 0.0f);
    f->w[i] += t->press * 0.6f * (float)frames * ISR; if (f->w[i] > 1.0f) f->w[i] = 1.0f;
    f->held[i] = 1;
  }
  for (int pi = 0; pi < FP_PARTS; pi++) {
    field_t *f = &FD[pi];
    int bars = F_BARS[PR[pi].stay];
    float co = bars && clock_runs ? f_exp2(-4.32f * (float)frames / ((float)bars * 4.0f * beat_len)) : 1.0f;   /* to a twentieth in that many bars */
    for (int i = f->n - 1; i >= 0; i--) {
      if (f->held[i]) { f->held[i] = 0; continue; }
      f->w[i] *= co;
      if (f->w[i] < 0.05f) field_cut(f, i);
    }
    if (!f->n) for (int i = 0; i < F_SLOTS; i++) field_off(pi, i);
  }
}

/* ================================================================ sends and punch-in effects ==================== */
const char *const FP_FX_NAME[FP_FX] = { "REPEAT 1", "REPEAT 1/2", "REPEAT 1/4", "RISE", "REVERSE", "TAPE STOP", "HALF", "DOUBLE",
  "WOBBLE", "CRUSH", "LOWPASS", "HIPASS", "GATE", "PUMP", "ECHO", "FREEZE" };
enum { FX_RPT1, FX_RPT2, FX_RPT4, FX_RISE, FX_REV, FX_STOP, FX_HALF, FX_DBL, FX_WOB, FX_CRUSH, FX_LP, FX_HP, FX_GATE, FX_PUMP, FX_ECHO, FX_FREEZE };

/* the chorus: a short line, two heads that drift */
#ifndef FP_CHO_N
#define FP_CHO_N 1024                               /* (a power of two, longer than 21 ms) */
#endif
#define CHN FP_CHO_N
static float cho_buf[CHN]; static int cho_w, cho_live; static float cho_p1, cho_p2 = 0.3f, cho_d1, cho_d2;

/* the echo, at half the sample rate, 16 bits: two lines that throw the sound across */
#ifndef FP_ECHO_N
#define FP_ECHO_N 12288
#endif
#define DLSC 8192.0f                                 /* 16-bit lines keep 12 dB of room over full level */
static int16_t ec_buf[2][FP_ECHO_N] FP_BIG; static int ec_w, ec_quiet = FP_ECHO_N;
static float ec_time, ec_lp[2], ec_z, ec_prev[2], echo_send;

/* the room, at half the sample rate: eight lines feeding each other, two all-passes on the way in */
#define RVN 8
#ifndef FP_ROOM_N
#define FP_ROOM_N 8192
#endif
static int16_t rv_buf[FP_ROOM_N] FP_BIG; static int rv_off[RVN], rv_len[RVN], rv_pos[RVN], rv_quiet = FP_ROOM_N;
static float rv_lp[RVN], rv_z, rv_prev[2];
static float ap_buf[2][256]; static int ap_len[2], ap_pos[2];
static float frz;

/* the punch-in effects' memory of the mix: the middle in full, the sides at a quarter of the rate */
#ifndef FP_HIST_N
#define FP_HIST_N 32768
#endif
#define HMASK (FP_HIST_N - 1)
#define SMASK (FP_HIST_N / 4 - 1)
static int16_t hist_m[FP_HIST_N] FP_BIG, hist_s[FP_HIST_N / 4] FP_BIG;
static uint32_t hw; static float hs_acc;
enum { RM_LIVE, RM_RPT, RM_RISE, RM_REV, RM_STOP, RM_HALF };
typedef struct { int mode; uint32_t p0; int32_t L, j; float pos, rate; int bent; } reader;   /* bent: this pass was read at another speed than its own */
static reader rd_cur, rd_old;
static float xf = 1;
static int cur_tm = -1;
/* DEPTH (and the pressure on an effect, which takes it from DEPTH upward) in the effects that had no use for it: left of
   the middle the effect is blended with what plays (30% of it at the left); right of the middle it is pushed: a REPEAT
   and REVERSE and HALF go lower (an octave at the right), DOUBLE higher (an octave more), FREEZE sinks what plays
   under the frozen room. In the middle each is as it was. Set once a block. */
static float fx_wet = 1, fx_dn = 1, fx_up = 1, fx_push, fx_pitch, fx_firm_t; static int fx_firm;
static inline void fx_blend(float *l, float *r, float ll, float lr) { if (fx_wet < 1.0f) { *l = ll + (*l - ll) * fx_wet; *r = lr + (*r - lr) * fx_wet; } }
#ifndef FP_WOB_N
#define FP_WOB_N 2048                               /* (a power of two, longer than 33 ms) */
#endif
#define WBN FP_WOB_N
static int16_t wob_buf[2][WBN]; static int wob_w, wob_fill; static float wob_mix, wob_ph, wob_ph2, wob_d;
static float crush_mix, crush_hold[2], crush_cnt;
static svf lpf[2], hpf[2]; static float lp_cut = 19000, hp_cut = 20, lp_mix, hp_mix, gate_g = 1, pump_g = 1;
static uint32_t blk_beat0;                           /* the beat clock at the block's start */

static inline void hread(uint32_t ip, float fr, float *l, float *r)
{
  float a = (float)hist_m[ip & HMASK], b = (float)hist_m[(ip + 1) & HMASK];
  float m = (a + (b - a) * fr) * (1.0f / DLSC);
  uint32_t qi = ip >> 2; float sf = ((float)(ip & 3) + fr) * 0.25f;
  float sa = (float)hist_s[qi & SMASK], sb = (float)hist_s[(qi + 1) & SMASK];
  float s = (sa + (sb - sa) * sf) * (1.0f / DLSC);
  *l = m + s; *r = m - s;
}
#define HEAD_BACK 8                                  /* a head starts this far behind the newest sample */
static void reader_init(reader *r, int m)
{
  int bl = (int)beat_len;
  r->mode = RM_LIVE; r->rate = 1; r->pos = 0; r->j = 0; r->p0 = hw - HEAD_BACK; r->L = 0; r->bent = 0;
  switch (m) {
  case FX_RPT1: r->mode = RM_RPT; r->L = bl; break;
  case FX_RPT2: r->mode = RM_RPT; r->L = bl / 2; break;
  case FX_RPT4: r->mode = RM_RPT; r->L = bl / 4; break;
  case FX_RISE: r->mode = RM_RISE; r->L = bl / 4; break;
  case FX_DBL:  r->mode = RM_RPT; r->L = bl / 2; r->rate = 2; break;
  case FX_REV:  r->mode = RM_REV; r->L = bl / 2; break;                 /* backwards, half a beat at a time */
  case FX_STOP: r->mode = RM_STOP; break;
  case FX_HALF: r->mode = RM_HALF; r->L = bl; r->rate = 0.5f; break;    /* half speed, a beat at a time */
  default: break;
  }
  if (r->mode == RM_RPT || r->mode == RM_RISE) { if (r->L < 64) r->L = 64; if (r->L > FP_HIST_N - 64) r->L = FP_HIST_N - 64; r->p0 = hw - (uint32_t)r->L; }
  if (r->mode == RM_REV) { if (r->L < 256) r->L = 256; if (r->L > FP_HIST_N / 2 - 64) r->L = FP_HIST_N / 2 - 64; }
  if (r->mode == RM_HALF) { if (r->L < 256) r->L = 256; if (r->L > FP_HIST_N - 256) r->L = FP_HIST_N - 256; }
}
static inline float seam(int32_t j, int32_t L) { float g = 1; int32_t e = L - j; if (e < 64) g = (float)e * (1.0f / 64.0f); if (j < 32) g *= (float)j * (1.0f / 32.0f); return g; }
static inline void reader_read(reader *r, float *l, float *rr, float depth, float live_l, float live_r)
{
  switch (r->mode) {
  case RM_RPT: case RM_RISE: {
    int ip = (int)r->pos;
    hread(r->p0 + (uint32_t)ip, r->pos - (float)ip, l, rr);
    float e = (float)r->L - r->pos, g = e < 64 ? e * (1.0f / 64.0f) : 1; if (r->pos < 32) g *= r->pos * (1.0f / 32.0f);
    if (r->mode == RM_RPT) {                         /* (the pass stays as long, on the beat; the slice is read slower or faster) */
      float rk = r->rate > 1.5f ? fx_up : fx_dn;
      if (rk != 1.0f) r->bent = 1;                   /* (a pass that was bent ends away from the slice's own end: it keeps
                                                        its seam to its last sample, also when DEPTH is back in the middle) */
      if (r->bent) g *= seam(r->j, r->L);
      *l *= g; *rr *= g;
      r->pos += r->rate * rk; while (r->pos >= (float)r->L) r->pos -= (float)r->L;
      if (++r->j >= r->L) { r->j = 0; r->pos = 0; r->bent = 0; }
      fx_blend(l, rr, live_l, live_r);
      return;
    }
    *l *= g; *rr *= g;
    r->pos += r->rate; if (r->pos >= (float)r->L) r->pos -= (float)r->L;
    if (r->mode == RM_RISE) { r->rate *= 1.0f + (0.35f + depth) / (beat_len * 2.0f); if (r->rate > 4) r->rate = 4; }
    return; }
  case RM_REV: {
    if (r->j >= r->L) { r->j = 0; r->pos = 0; r->p0 = hw - HEAD_BACK; }
    {                                                /* how far back the pass has read is kept in pos and grows by fx_dn a
                                                        sample: a DEPTH that moves (a finger's pressure on the effect moves
                                                        it all the time) bends the speed, and never jumps the place. In the
                                                        middle pos is j, a whole number: the same samples as ever. */
      int xi = (int)r->pos; float fr = r->pos - (float)xi;
      if (fr > 0.0f) hread(r->p0 - (uint32_t)xi - 1u, 1.0f - fr, l, rr); else hread(r->p0 - (uint32_t)xi, 0, l, rr);
    }
    float g = seam(r->j, r->L); *l *= g; *rr *= g;
    r->j++; r->pos += fx_dn;
    fx_blend(l, rr, live_l, live_r);
    return; }
  case RM_STOP: {
    hread(r->p0, r->pos, l, rr); *l *= r->rate; *rr *= r->rate;
    r->pos += r->rate; if (r->pos >= 1) { r->pos -= 1; r->p0++; }
    float T = (0.25f + 1.2f * depth) * SR, Tmax = 2.0f * (float)(FP_HIST_N - 512);
    if (T > Tmax) T = Tmax;
    r->rate -= 1.0f / T; if (r->rate < 0) r->rate = 0;
    return; }
  case RM_HALF: {
    if (r->j >= r->L) { r->j = 0; r->pos = 0; r->p0 = hw - HEAD_BACK; }
    { int xi = (int)r->pos; hread(r->p0 + (uint32_t)xi, r->pos - (float)xi, l, rr); }   /* (pos, as in REVERSE: half a
                                                        sample a sample in the middle, less when DEPTH pushes) */
    float g = seam(r->j, r->L); *l *= g; *rr *= g;
    r->j++; r->pos += 0.5f * fx_dn;
    fx_blend(l, rr, live_l, live_r);
    return; }
  default: *l = live_l; *rr = live_r; return;
  }
}
static inline int frozen_mode(int m) { return m == RM_RPT || m == RM_RISE; }

/* ================================================================ init + the block ============================== */
static float smooth_lvl[FP_PARTS], smooth_pan[FP_PARTS];

void fp_engine_init(float sr)
{
  SR = sr; ISR = 1.0f / sr;
  for (int i = 0; i <= 1025; i++) {                    /* the sine, from its series, a quarter at a time */
    int qd = (i >> 8) & 3, r = i & 255;
    float x = (float)((qd & 1) ? 256 - r : r) * (1.5707963f / 256.0f), x2 = x * x;
    float y = x * (1.0f - x2 * (1.0f / 6.0f - x2 * (1.0f / 120.0f - x2 * (1.0f / 5040.0f - x2 * (1.0f / 362880.0f - x2 * (1.0f / 39916800.0f))))));
    SIN[i] = (qd & 2) ? -y : y;
  }
  static const int RL[RVN] = { 1423, 1637, 1811, 1999, 2203, 2399, 2617, 2803 };   /* at 48 kHz, full rate */
  /* The eight lines lie one after the other in rv_buf. Where they do not fit (a VIBE host past about 209 kHz; the
     FM-1 at 44.1 kHz and any host up to 192 kHz fit, and are laid out as before to the sample) all are made shorter
     by one factor: a smaller room, but inside its memory. Each keeps at least 9 samples, and room for the rest. */
  float want = 0.0f, fit = 1.0f;
  for (int i = 0; i < RVN; i++) want += (float)RL[i] * sr * (0.5f / 48000.0f);
  if (want + (float)RVN > (float)FP_ROOM_N) fit = (float)(FP_ROOM_N - 2 * RVN) / want;
  int off = 0;
  for (int i = 0; i < RVN; i++) {
    int l = (int)((float)RL[i] * sr * (0.5f / 48000.0f) * fit) | 1;
    if (l < 9) l = 9;
    if (off + l > FP_ROOM_N - 9 * (RVN - 1 - i)) l = FP_ROOM_N - 9 * (RVN - 1 - i) - off;
    rv_off[i] = off; rv_len[i] = l; rv_pos[i] = 0; off += l;
  }
  ap_len[0] = (int)(142 * sr * (0.5f / 48000.0f)); ap_len[1] = (int)(379 * sr * (0.5f / 48000.0f));
  for (int i = 0; i < 2; i++) { if (ap_len[i] > 250) ap_len[i] = 250; if (ap_len[i] < 4) ap_len[i] = 4; }
  beat_len = sr * 0.5f;
  ec_time = beat_len * 0.375f; while (ec_time > FP_ECHO_N - 8) ec_time *= 0.5f;   /* as the render's own target: 0.75 of a beat is past the buffer's end */
  cho_d1 = 0.012f * sr; cho_d2 = 0.016f * sr;
  /* every piece of loop memory free, and so no part holding any: a start again (the simulator's reboot) found the
     parts still holding theirs and gave them back once more, one past the free list's end (an address checker, 12-12) */
  memset(PP, 0, sizeof PP);
  ch_nfree = 0; for (int i = FP_EV_CHUNKS - 1; i >= 0; i--) ch_free[ch_nfree++] = (fp_chunk)i;
  fx_pitch = 0.0f; fx_firm = 0; fx_firm_t = 0.0f;   /* (the pitch effects' push and firm press: from nothing too) */
  static const int DEF_SOUND[FP_PARTS] = { 27, 7, 0, 12 };
  for (int i = 0; i < FP_PARTS; i++) {
    fp_part_prm *p = &fp_prm.part[i];
    p->sound = DEF_SOUND[i]; p->oct = 0; p->mute = 0;
    p->tone = p->attack = p->release = p->space = p->press = p->slide = 0.5f; p->glide = 1.0f;
    p->level = 0.8f; p->pan = i == 2 ? 0.2f : i == 0 ? -0.1f : 0.0f;
    p->density = 1.0f; p->drift = 0.0f; p->rate = 1; p->stay = 2; p->dice = 1;
    p->porta = p->vib = p->trem = 0.0f; p->vdelay = 0.3f;
    PR[i].dens = 65536u; PR[i].rate = 1; PR[i].stay = 2; PR[i].hold = 4; FD[i].k = -1;
    PR[i].atk = PR[i].rel = 1; PR[i].press = PR[i].slide = PR[i].glide = 1; PR[i].tone = 0.5f; PR[i].space = 1.0f; PR[i].level = 0.8f; PR[i].sound = DEF_SOUND[i];
    smooth_lvl[i] = p->level; smooth_pan[i] = p->pan;
  }
  fp_prm.fx_depth = 0.5f; fp_prm.drive = 0.15f; fp_prm.volume = 0.8f; fp_prm.echo = 0.5f; fp_prm.reverb = 0.5f; fp_prm.after = 0; fp_prm.latency = 0; fp_prm.tempo = 120;
  fp_st.ev_free = ch_nfree * FP_EV_CHUNK;
#ifdef FP_TEST_CLK0                                    /* (tests start the clocks just before they go round) */
  clk = origin = freeclk = hw = FP_TEST_CLK0;
#endif
}

static void command(const fp_cmd *c)
{
  static const float STEP[3] = { 0.06f, 0.02f, 0.03f };   /* how far a finger must move before a layer writes it down */
  switch (c->cmd) {
  case C_ON: {
    int s = c->a % FP_TOUCH, pi = c->b & 3; ltouch *t = &LT[s];
    if (t->on) { voice_off((uint32_t)s + 1, 0.5f); if (PP[t->part].t_rec[s]) { ev_put(t->part, E_OFF, PP[t->part].t_serial[s], 32768); PP[t->part].t_rec[s] = 0; } }
    t->on = 1; t->part = (uint8_t)pi; t->note = c->c & 127; t->autop = ((int)c->w & ON_AUTO) != 0; t->vel = c->v; t->bend = 0; t->press = 0; t->slide = 0;
    t->paint = ((int)c->w & ON_PAINT) != 0;
    if (t->paint) { field_paint(pi, t->note, 0.4f + 0.6f * t->vel); field_heard(pi, t->note); }   /* as heavy as it was struck */
    voice_on((uint32_t)s + 1, G_LIVE, pi, t->note, t->vel, t->autop);
    if (rec_open(&PP[pi])) rec_touch_on(pi, s);
    break; }
  case C_OFF: {
    int s = c->a % FP_TOUCH; ltouch *t = &LT[s];
    if (!t->on) break;
    voice_off((uint32_t)s + 1, c->v);
    part_t *p = &PP[t->part];
    if (p->t_rec[s]) { ev_put(t->part, E_OFF, p->t_serial[s], (int)(c->v * 65535.0f)); p->t_rec[s] = 0; }
    t->on = 0;
    break; }
  case C_BEND: case C_PRESS: case C_SLIDE: {
    int s = c->a % FP_TOUCH, k = c->cmd - C_BEND; ltouch *t = &LT[s];
    if (!t->on) break;
    voice_move((uint32_t)s + 1, k, c->v);
    if (k == 0) t->bend = c->v; else if (k == 1) t->press = c->v; else t->slide = c->v;
    part_t *p = &PP[t->part];
    if (p->t_rec[s] && f_abs(c->v - p->t_last[s][k]) >= STEP[k]) {
      p->t_last[s][k] = c->v;
      ev_put(t->part, E_BEND + k, p->t_serial[s], k == 0 ? enc_bend(c->v) : k == 1 ? (int)(c->v * 65535.0f) : enc_bi(c->v));
    }
    break; }
  case C_GLOBAL: {
    int pi = c->a & 3, k = c->b; part_t *p = &PP[pi];
    if (k >= 3) { group_move(pi, G_LIVE, 3, 0); if (rec_open(p)) ev_put(pi, E_GOFF, 0xFFFF, 0); p->g_last[0] = p->g_last[1] = p->g_last[2] = -99; break; }
    group_move(pi, G_LIVE, k, c->v);
    if (rec_open(p) && f_abs(c->v - p->g_last[k]) >= STEP[k]) {
      p->g_last[k] = c->v;
      ev_put(pi, E_GBEND + k, 0xFFFF, k == 0 ? enc_bend(c->v) : k == 1 ? (int)(c->v * 65535.0f) : enc_bi(c->v));
    }
    break; }
  case C_REC: {
    int pi = c->a & 3; part_t *p = &PP[pi];
    if (rec_open(p)) rec_stop(pi);
    else {
      for (int i = 0; i < FP_PARTS; i++) if (i != pi && rec_open(&PP[i]) && !PP[i].target) rec_stop(i);   /* one layer at a time */
      if (!running && any_loop()) play_all();
      rec_start(pi);
    }
    break; }
  case C_UNDO: part_undo(c->a & 3); break;
  case C_REDO: part_redo(c->a & 3); break;
  case C_CLEAR: if (c->b) field_clear(c->a & 3); else part_clear(c->a & 3); break;   /* (b: its field only) */
  case C_PLAY: if (c->b == 1) play_host(); else play_all(); break;   /* (b 1: the host's start, from the audio flow) */
  case C_STOP: stop_all(); break;
  case C_CLEAR_ALL: for (int i = 0; i < FP_PARTS; i++) part_clear(i); running = 0; M = 0; break;
  case C_PANIC:
    for (int i = 0; i < FP_TOUCH; i++) if (LT[i].on) {
      part_t *p = &PP[LT[i].part];
      voice_off((uint32_t)i + 1, 0.8f); LT[i].on = 0;
      if (p->t_rec[i]) { ev_put(LT[i].part, E_OFF, p->t_serial[i], 52000); p->t_rec[i] = 0; }
    }
    for (int i = 0; i < FP_PARTS; i++) {
      /* the pad let go of the keys' notes: a layer being written says so too, or it plays the last bend and pressure
         on from its next round's first note (as C_GLOBAL's "off" does) */
      if (gon[i][G_LIVE] && rec_open(&PP[i])) { ev_put(i, E_GOFF, 0xFFFF, 0); PP[i].g_last[0] = PP[i].g_last[1] = PP[i].g_last[2] = -99; }
      group_move(i, G_LIVE, 3, 0); if (c->a) { field_clear(i); voices_off_where(i, G_LIVE, 0); }
    }
    break;
  default: break;
  }
}

/* the beat: the first loop's (as many beats as bring it to 75 a minute or more), or the tempo that was set */
static int beats_of(int len, float *bpm)
{
  int b = 1; float t = 60.0f * SR / (float)len;
  while (t < 75.0f && b < 64) { b *= 2; t *= 2; }
  *bpm = t;
  return b;
}
static void tempo_set(void)
{
  if (M > 0) {
    float bpm; int b = beats_of(M, &bpm);
    beat_len = (float)M / (float)b; fp_st.beats = b; fp_st.bpm = bpm;
    if ((int32_t)(clk - origin) > (1 << 29)) { uint32_t step = (uint32_t)M * 8u; origin += ((1u << 28) / step) * step; }   /* (the start keeps up with the clock) */
  } else {
    if (fp_prm.host_bpm > 0) {                         /* a host's tempo, as it is (folded into 60..200) */
      float t = fp_prm.host_bpm; while (t > 200.0f) t *= 0.5f; while (t < 60.0f) t *= 2.0f;
      beat_len = SR * 60.0f / t; fp_st.beats = 0; fp_st.bpm = t;
    } else {
    int t = fp_prm.tempo; if (!t) t = 120; if (t < 75) t = 75; if (t > 148) t = 148;
    beat_len = (float)(int)(SR * 60.0f / (float)t + 0.5f); fp_st.beats = 0; fp_st.bpm = (float)t;
    }
  }
}

/* ---- the first step: what the block holds ---------------------------------------------------------------------- */
void fp_block_begin(int frames)
{
  if (frames > FP_BLOCK) frames = FP_BLOCK;
  frames -= frames % FP_SUB; if (frames < FP_SUB) frames = FP_SUB;
  blk_frames = frames; blk_sub = frames / FP_SUB;
  n_onr = 0;
  for (int i = 0; i < FP_VOICES; i++) {
    voice *v = &V[i]; v->nops = 0;
    if (!v->r.on) {
#ifdef FP_HOST
      if (v->c_on && v->c_gate && v->c_owner) fp_held[i] = v->c_owner;
#endif
      v->c_on = 0; v->c_gate = 0; v->c_owner = 0;
    }
  }
#ifdef FP_HOST
  for (int k = 0; k < FP_PACKS; k++) { fp_pk_ack[k] = fp_pk_gen[k]; }   /* (the loader waits for its 0 here before it writes: a voice
                                                        of the slot reads no sample after this block began) */
  __atomic_thread_fence(__ATOMIC_ACQ_REL);
#endif

  /* what the knobs say, once a block */
  float bk = 1.0f - f_coef(0.02f, SR / (float)frames);     /* levels move there in about 20 ms */
  for (int i = 0; i < FP_PARTS; i++) {
    const fp_part_prm *u = &fp_prm.part[i]; partprm *p = &PR[i];
    p->sound = snd(u->sound);
    p->tone = f_clamp(u->tone, 0, 1);
    p->atk = f_exp2((f_clamp(u->attack, 0, 1) - 0.5f) * 8.0f);
    p->dat = f_clamp(u->attack, 0, 1) - 0.5f;
    p->rel = f_exp2((f_clamp(u->release, 0, 1) - 0.5f) * 6.0f);
    p->space = f_clamp(u->space, 0, 1) * 2.0f;
    p->press = f_clamp(u->press, 0, 1) * 2.0f;
    p->slide = f_clamp(u->slide, 0, 1) * 2.0f;
    p->glide = f_clamp(u->glide, 0, 1);
    p->oct = u->oct < -2 ? -2 : u->oct > 2 ? 2 : u->oct;
    p->dens = (uint32_t)(f_clamp(u->density, 0, 1) * 65536.0f);
    p->drift = f_clamp(u->drift, 0, 1); p->dp = (uint32_t)(p->drift * 65536.0f);
    { float k = f_clamp(u->porta, 0, 1); p->porta = k * k * 0.6f;              /* GLIDE: up to 0.6 s more (half way: 0.15 s) */
      p->vib = f_clamp(u->vib, 0, 1);                                            /* VIBRATO: up to a semitone either way (30: a chip lead's) */
      p->vdly = f_clamp(u->vdelay, 0, 1) * 1.2f;                                 /* DELAY: up to 1.2 s */
      p->trem = f_clamp(u->trem, 0, 1) * 0.9f; }                                 /* TREMOLO: down to a tenth at its deepest */
    p->hold = p->drift > 0.66f ? 1 : p->drift > 0.33f ? 2 : 4;
    p->rate = u->rate < 0 ? 0 : u->rate >= FP_RATES ? FP_RATES - 1 : u->rate;
    p->stay = u->stay < 0 ? 0 : u->stay >= FP_STAYS ? FP_STAYS - 1 : u->stay;
    { int d = u->dice < 1 ? 1 : u->dice > FP_DICE ? FP_DICE : u->dice; p->seed = dice_lane(0x46504D31u + (uint32_t)d * 0x9E3779B9u, (uint32_t)i); fp_st.f_dice[i] = d; }
    int mute = u->mute != 0;
    cur_sub = 0;
    if (mute && !p->mute) { voices_off_where(i, -1, 1); field_quiet(i); }
    p->mute = mute;
    p->level = f_clamp(u->level, 0, 1); p->pan = f_clamp(u->pan, -1, 1);
    /* its place in the mix: where it is now and where the block takes it */
    partmix *m = &PMX[i];
    float l0 = smooth_lvl[i], p0 = smooth_pan[i];
    smooth_lvl[i] += (p->level - l0) * bk; smooth_pan[i] += (p->pan - p0) * bk;
    float l1 = smooth_lvl[i], p1 = smooth_pan[i];
    float a0 = l0 * 2.2f * (p0 > 0 ? 1.0f - p0 : 1.0f), b0 = l0 * 2.2f * (p0 < 0 ? 1.0f + p0 : 1.0f);
    float a1 = l1 * 2.2f * (p1 > 0 ? 1.0f - p1 : 1.0f), b1 = l1 * 2.2f * (p1 < 0 ? 1.0f + p1 : 1.0f);
    m->l0 = a0; m->r0 = b0; m->dl = (a1 - a0) / (float)blk_sub; m->dr = (b1 - b0) / (float)blk_sub;
    const fp_sound *s = SND(p->sound);
    float sx = p->space > 1.0f ? p->space - 1.0f : 0.0f;   /* SPACE past the middle also fills a dry sound's sends up toward an
                                                        echo of 0.3 and a room of 0.45 (the basses, the kits had almost none
                                                        to turn up); a sound that has that much already is as it was */
    float fd = s->dly < 0.3f ? 0.3f - s->dly : 0.0f, fr = s->rev < 0.45f ? 0.45f - s->rev : 0.0f;
    m->send[0] = s->cho; m->send[1] = s->dly * p->space + sx * fd; m->send[2] = s->rev * p->space + sx * fr;
    if (m->send[1] > 1) m->send[1] = 1; if (m->send[2] > 1) m->send[2] = 1;
  }
  lat = fp_prm.latency; if (lat < 0) lat = 0; if (lat > 8192) lat = 8192;
  tempo_set();

  /* what was asked for: the pad's notes from this very interrupt, then the panel's */
  cur_sub = 0;
  rec_tick();
  for (int k = 0; k < aqn; k++) command(&aq[k]);
  aqn = 0;
  uint32_t w = qw;
  for (uint32_t k = qr; k != w; k++) command(&q[k % QN]);
  qr = w;

  /* the beat clock the gate and the pump run on */
  { int32_t c = (int32_t)(clk - origin); blk_beat0 = running ? (uint32_t)(c < 0 ? 0 : c) : freeclk; }

  /* the phrase the dice count in: the first loop – twice, four times, until it has eight beats – or two bars of the
     tempo. A phrase of another length than the block before had: the fields go on from where that puts them */
  {
    float bpm; uint32_t len = M > 0 ? (uint32_t)M : 8u * (uint32_t)(int32_t)beat_len; int b = M > 0 ? beats_of(M, &bpm) : 8;
    while (b < 8) { b *= 2; len *= 2; }
    int changed = len != ph_len || b != ph_beats;
    ph_len = len; ph_beats = b; ph_pos = blk_beat0 % len; ph_cyc = blk_beat0 / len;
    if (changed) for (int i = 0; i < FP_PARTS; i++) { FD[i].cyc = ph_cyc; FD[i].k = (int32_t)((float)ph_pos / (float)len * (float)(b * F_SPB[PR[i].rate])); }
    drift_t = ph_cyc * (uint32_t)(b * 128) + (uint32_t)((float)ph_pos * (128.0f / beat_len));
  }
  fields_tend(frames, running || !M);

  /* the loops and the fields: every event of the block, on its step */
  if (running) {
    for (int s = 0; s < blk_sub; s++) {
      cur_sub = s;
      loops_play(FP_SUB);
      fields_play();
      clk += FP_SUB;
      rec_tick();
    }
  } else {
    if (!M) for (int s = 0; s < blk_sub; s++) { cur_sub = s; fields_play(); }   /* no loop yet: the fields play on the tempo's own clock */
    else for (int i = 0; i < FP_PARTS; i++) field_quiet(i);                     /* the loops are stopped: so are the fields */
    freeclk += (uint32_t)frames;
  }
  cur_sub = 0;
}

/* ---- the last step: the mix ------------------------------------------------------------------------------------ */
void fp_block_end(float *out_l, float *out_r)
{
  const bus_t *b0 = &BUS[0], *b1 = &BUS[1];
  float depth = fp_fx_live >= 0 ? fp_fx_live : fp_prm.fx_depth;
  depth = f_clamp(depth, 0, 1);
  fx_push = depth > 0.5f ? (depth - 0.5f) * 2.0f : 0.0f;
  /* How far the effects that move the pitch (REPEAT, REVERSE, HALF lower, DOUBLE higher) go: DEPTH's own push, as
     the knob is set. A finger's pressure on the effect does not bend them: a press as one plays leaves a repeat in
     tune, and only a firm press (past 0.72 for 60 ms, let go below 0.6) takes it the whole octave, with a quick
     glide. (The 60 ms: a hard strike on an effect's square may start high and settle; that is not a firm press.) */
  {
    float d = f_clamp(fp_prm.fx_depth, 0, 1), want = d > 0.5f ? (d - 0.5f) * 2.0f : 0.0f;
    float pr = (fp_fx_live >= 0 && d < 0.999f) ? (fp_fx_live - d) / (1.0f - d) : 0.0f;
    if (fx_firm) { if (pr < 0.6f) { fx_firm = 0; fx_firm_t = 0; } }
    else if (pr > 0.72f) { fx_firm_t += (float)blk_frames * ISR; if (fx_firm_t >= 0.06f) fx_firm = 1; }
    else fx_firm_t = 0;
    if (fx_firm) want = 1.0f;
    float k = (float)blk_frames * ISR * (1.0f / 0.015f); if (k > 1.0f) k = 1.0f;   /* (15 ms) */
    fx_pitch += (want - fx_pitch) * k;
    if (f_abs(want - fx_pitch) < 1e-4f) fx_pitch = want;
  }
  fx_dn = fx_pitch > 0.0f ? f_exp2(-fx_pitch) : 1.0f; fx_up = fx_pitch > 0.0f ? f_exp2(fx_pitch) : 1.0f;
  fx_wet = depth < 0.5f ? 0.3f + 1.4f * depth : 1.0f;
  uint32_t mask = fp_fx_mask;
  int tm = -1;
  static const int ORDER[8] = { FX_RISE, FX_RPT4, FX_RPT2, FX_RPT1, FX_DBL, FX_STOP, FX_REV, FX_HALF };
  for (int i = 0; i < 8; i++) if (mask & (1u << ORDER[i])) { tm = ORDER[i]; break; }
  if (tm != cur_tm) { rd_old = rd_cur; reader_init(&rd_cur, tm); cur_tm = tm; xf = 0; }
  float vol = f_clamp(fp_prm.volume, 0, 1), drive = 1.0f + f_clamp(fp_prm.drive, 0, 1) * 4.0f;
  float echo_lvl = f_clamp(fp_prm.echo, 0, 1), rev_lvl = f_clamp(fp_prm.reverb, 0, 1);
  int wob_on = (mask >> FX_WOB) & 1, crush_on = (mask >> FX_CRUSH) & 1, lp_on = (mask >> FX_LP) & 1, hp_on = (mask >> FX_HP) & 1,
      gate_on = (mask >> FX_GATE) & 1, pump_on = (mask >> FX_PUMP) & 1, echo_on = (mask >> FX_ECHO) & 1, frz_on = (mask >> FX_FREEZE) & 1;
  float lp_target = lp_on ? 180.0f + (1.0f - depth) * 1600.0f : 19000.0f, hp_target = hp_on ? 300.0f + depth * 3600.0f : 20.0f;
  float fcoef = 1.0f - f_coef(0.09f, SR / (float)FP_SUB);
  /* the echo's time: three sixteenths of the beat the first loop made (in half-rate samples) */
  float dtg = beat_len * 0.375f; while (dtg > FP_ECHO_N - 8) dtg *= 0.5f; if (dtg < 128) dtg = 128;
  float outg = vol * (1.0f / (0.6f + 0.4f * drive)) * 1.25f;
  float opk = 0;
  const float xfi = 1.0f / (SR * 0.006f);
  const float xfade = 1.0f / (SR * 0.005f);         /* (LOWPASS and HIPASS come and go in 5 ms) */
  const int half = FP_SUB / 2;

  for (int s = 0; s < blk_sub; s++) {
    float dl[FP_SUB], dr[FP_SUB], sv[FP_SUB];
    const int o = s * FP_SUB;
    for (int k = 0; k < FP_SUB; k++) { dl[k] = b0->x[B_L][o + k] + b1->x[B_L][o + k]; dr[k] = b0->x[B_R][o + k] + b1->x[B_R][o + k]; sv[k] = b0->x[B_REV][o + k] + b1->x[B_REV][o + k]; }

    /* chorus */
    if (b0->used[B_CHO] || b1->used[B_CHO]) cho_live = CHN + FP_SUB;
    if (cho_live > 0) {
      cho_live -= FP_SUB;
      cho_p1 += 0.6f * ISR * FP_SUB; if (cho_p1 >= 1) cho_p1 -= 1; cho_p2 += 0.47f * ISR * FP_SUB; if (cho_p2 >= 1) cho_p2 -= 1;
      float e1 = (0.012f + 0.004f * fsin(cho_p1)) * SR, e2 = (0.016f + 0.005f * fsin(cho_p2)) * SR;
      if (e1 > CHN - 4) e1 = CHN - 4; if (e2 > CHN - 4) e2 = CHN - 4;
      float d1 = cho_d1, d2 = cho_d2, dd1 = (e1 - d1) * (1.0f / FP_SUB), dd2 = (e2 - d2) * (1.0f / FP_SUB);
      cho_d1 = e1; cho_d2 = e2;
      int w = cho_w;
      const float *c0 = b0->x[B_CHO] + o, *c1 = b1->x[B_CHO] + o;
      for (int k = 0; k < FP_SUB; k++) {
        cho_buf[w] = c0[k] + c1[k];
        d1 += dd1; d2 += dd2;
        float r1 = (float)(w + CHN) - d1, r2 = (float)(w + CHN) - d2; int i1 = (int)r1, i2 = (int)r2; float f1 = r1 - (float)i1, f2 = r2 - (float)i2;
        float a1 = cho_buf[i1 & (CHN - 1)], a2 = cho_buf[i2 & (CHN - 1)];
        dl[k] += a1 + (cho_buf[(i1 + 1) & (CHN - 1)] - a1) * f1;
        dr[k] += a2 + (cho_buf[(i2 + 1) & (CHN - 1)] - a2) * f2;
        w = (w + 1) & (CHN - 1);
      }
      cho_w = w;
    }

    /* the echo: ping-pong, a little darker each time round; ECHO (punch-in) throws the whole mix into it */
    echo_send += ((echo_on ? 0.5f + 0.5f * depth : 0.0f) - echo_send) * 0.062f; echo_send = snap0(echo_send);
    if (b0->used[B_DLY] || b1->used[B_DLY] || echo_send > 1e-4f) ec_quiet = 0;
    if (ec_quiet < FP_ECHO_N) {
      const float *e0 = b0->x[B_DLY] + o, *e1 = b1->x[B_DLY] + o;
      float fbk = 0.42f + 0.38f * echo_send, eg = echo_lvl * 1.2f + echo_send * 0.9f, rs = 0.15f * echo_lvl;
      float lp0 = ec_lp[0], lp1 = ec_lp[1], z = ec_z, pl = ec_prev[0], pr = ec_prev[1], tme = ec_time;
      int w = ec_w, quiet = ec_quiet;
      for (int j = 0; j < half; j++) {
        int k = 2 * j;
        float x0 = e0[k] + e1[k] + (dl[k] + dr[k]) * 0.5f * echo_send, x1 = e0[k + 1] + e1[k + 1] + (dl[k + 1] + dr[k + 1]) * 0.5f * echo_send;
        float xin = 0.25f * z + 0.5f * x0 + 0.25f * x1; z = x1;
        tme += (dtg - tme) * 0.0008f;
        float rp = (float)(w + FP_ECHO_N) - tme; int i0 = (int)rp; float fr = rp - (float)i0;
        if (i0 >= FP_ECHO_N) i0 -= FP_ECHO_N;
        int i1 = i0 + 1; if (i1 >= FP_ECHO_N) i1 = 0;
        float el = ((float)ec_buf[0][i0] + (float)(ec_buf[0][i1] - ec_buf[0][i0]) * fr) * (1.0f / DLSC);
        float er = ((float)ec_buf[1][i0] + (float)(ec_buf[1][i1] - ec_buf[1][i0]) * fr) * (1.0f / DLSC);
        lp0 += (el - lp0) * 0.6975f; lp1 += (er - lp1) * 0.6975f;
        int16_t wl = q16(xin + lp1 * fbk, DLSC), wr = q16(lp0 * fbk, DLSC);
        ec_buf[0][w] = wl; ec_buf[1][w] = wr; if (++w >= FP_ECHO_N) w = 0;
        quiet = (wl | wr) ? 0 : quiet + 1;
        float ml = 0.5f * (pl + el), mr = 0.5f * (pr + er); pl = el; pr = er;
        dl[k] += ml * eg; dr[k] += mr * eg; dl[k + 1] += el * eg; dr[k + 1] += er * eg;
        sv[k] += (ml + mr) * rs; sv[k + 1] += (el + er) * rs;
      }
      ec_w = w; ec_z = z; ec_prev[0] = pl; ec_prev[1] = pr; ec_time = tme; ec_quiet = quiet;
      ec_lp[0] = snap0(lp0); ec_lp[1] = snap0(lp1);
      if (ec_quiet >= FP_ECHO_N) { ec_lp[0] = ec_lp[1] = ec_z = ec_prev[0] = ec_prev[1] = 0; }
    } else ec_time += (dtg - ec_time) * 0.0127f;         /* (silent: its time still follows the beat) */

    /* the room; FREEZE holds what is in it */
    frz += ((frz_on ? 1.0f : 0.0f) - frz) * 0.047f; frz = snap0(frz);
    if (b0->used[B_REV] || b1->used[B_REV] || ec_quiet < FP_ECHO_N || frz > 1e-4f) rv_quiet = 0;
    if (rv_quiet < FP_ROOM_N / 2) {
      float cap = (frz_on && frz < 0.7f) ? 0.25f : 0.0f, live = 1.0f - frz;
      /* REVERB is the room's size as well as its level: left of the middle a smaller, shorter room, right of it a
         bigger one with a longer tail (SPACE is how much of a part goes in). In the middle, as before. */
      float gs = rev_lvl > 0.5f ? 0.86f + 0.14f * (rev_lvl - 0.5f) : 0.86f - 0.2f * (0.5f - rev_lvl);
      float g = gs + 0.14f * frz, dmf = 0.42f + 0.58f * frz, dmp = 1.0f - (1.0f - dmf) * (1.0f - dmf);
      float rg = rev_lvl * 0.5f + (rev_lvl > 0.5f ? 0.25f * (rev_lvl - 0.5f) : 0.0f) + frz * 0.35f * fx_wet, z = rv_z, pl = rv_prev[0], pr = rv_prev[1];
      if (g > 1.0f) g = 1.0f;
      float dk = 1.0f - 0.75f * fx_push * frz;       /* (FREEZE pushed: what plays sinks under the frozen room) */
      int any = 0;
      for (int j = 0; j < half; j++) {
        int k = 2 * j;
        float x0 = sv[k] * live + (dl[k] + dr[k]) * cap, x1 = sv[k + 1] * live + (dl[k + 1] + dr[k + 1]) * cap;
        float inx = 0.25f * z + 0.5f * x0 + 0.25f * x1; z = x1;
        for (int a = 0; a < 2; a++) {                  /* two all-passes smear the way in */
          float d = ap_buf[a][ap_pos[a]], x = inx + d * 0.5f;
          ap_buf[a][ap_pos[a]] = snap0(x); if (++ap_pos[a] >= ap_len[a]) ap_pos[a] = 0;
          inx = d - x * 0.5f;
        }
        float rd[RVN], sum = 0;
        for (int a = 0; a < RVN; a++) { rd[a] = (float)rv_buf[rv_off[a] + rv_pos[a]] * (1.0f / DLSC); rv_lp[a] += (rd[a] - rv_lp[a]) * dmp; sum += rv_lp[a]; }
        sum *= 2.0f / RVN;
        float wl = 0, wr = 0;
        for (int a = 0; a < RVN; a++) {
          int16_t wv = q16((rv_lp[a] - sum) * g + inx, DLSC);
          rv_buf[rv_off[a] + rv_pos[a]] = wv; if (++rv_pos[a] >= rv_len[a]) rv_pos[a] = 0;
          any |= wv;
          if (a & 1) wr += rd[a] * (a & 2 ? 1.0f : -1.0f); else wl += rd[a] * (a & 2 ? 1.0f : -1.0f);
        }
        float ml = 0.5f * (pl + wl), mr = 0.5f * (pr + wr); pl = wl; pr = wr;
        dl[k] = dl[k] * dk + ml * rg; dr[k] = dr[k] * dk + mr * rg; dl[k + 1] = dl[k + 1] * dk + wl * rg; dr[k + 1] = dr[k + 1] * dk + wr * rg;
      }
      rv_z = z; rv_prev[0] = pl; rv_prev[1] = pr;
      for (int a = 0; a < RVN; a++) rv_lp[a] = snap0(rv_lp[a]);
      rv_quiet = any ? 0 : rv_quiet + half;
      if (rv_quiet >= FP_ROOM_N / 2) { rv_z = rv_prev[0] = rv_prev[1] = 0; for (int a = 0; a < RVN; a++) rv_lp[a] = 0; memset(ap_buf, 0, sizeof ap_buf); }
    }

    /* the punch-in effects: the mix's memory and its heads */
    float *ol = out_l + o, *orr = out_r + o;
    int hold = frozen_mode(rd_cur.mode) || (xf < 1 && frozen_mode(rd_old.mode));
    int heads = rd_cur.mode != RM_LIVE || xf < 1;
    for (int k = 0; k < FP_SUB; k++) {
      float yl = dl[k], yr = dr[k];
      if (!hold) {
        hist_m[hw & HMASK] = q16((yl + yr) * 0.5f, DLSC);
        hs_acc += (yl - yr) * 0.125f;
        if ((hw & 3) == 3) { hist_s[(hw >> 2) & SMASK] = q16(hs_acc, DLSC); hs_acc = 0; }
        hw++;
      }
      if (heads) {
        float al, ar;
        reader_read(&rd_cur, &al, &ar, depth, yl, yr);
        if (xf < 1) { float bl, br; reader_read(&rd_old, &bl, &br, depth, yl, yr); al = bl + (al - bl) * xf; ar = br + (ar - br) * xf; xf += xfi; }
        yl = al; yr = ar;
      }
      ol[k] = yl; orr[k] = yr;
    }

    /* WOBBLE: a tape that drags (its line fills first, then it fades in) */
    if (wob_on || wob_mix > 0) {
      float tgt = wob_on && wob_fill >= WBN ? 1.0f : 0.0f;
      wob_ph += (1.2f + 3.0f * depth) * ISR * FP_SUB; if (wob_ph >= 1) wob_ph -= 1;
      wob_ph2 += 9.0f * ISR * FP_SUB; if (wob_ph2 >= 1) wob_ph2 -= 1;
      float e = (400.0f + (250.0f + 900.0f * depth) * (1.0f + fsin(wob_ph)) * 0.5f + 12.0f * fsin(wob_ph2)) * (SR * (1.0f / 48000.0f));
      if (e > WBN - 8) e = WBN - 8;
      if (wob_d <= 0) wob_d = e;
      float d = wob_d, dd = (e - d) * (1.0f / FP_SUB); wob_d = e;
      int w = wob_w;
      for (int k = 0; k < FP_SUB; k++) {
        wob_buf[0][w] = q16(ol[k], DLSC); wob_buf[1][w] = q16(orr[k], DLSC);
        wob_mix += (tgt - wob_mix) * 0.001f;
        d += dd;
        float rp = (float)(w + WBN) - d; int i0 = (int)rp; float f2 = rp - (float)i0;
        float a0 = (float)wob_buf[0][i0 & (WBN - 1)], a1 = (float)wob_buf[1][i0 & (WBN - 1)];
        float wl = (a0 + ((float)wob_buf[0][(i0 + 1) & (WBN - 1)] - a0) * f2) * (1.0f / DLSC);
        float wr = (a1 + ((float)wob_buf[1][(i0 + 1) & (WBN - 1)] - a1) * f2) * (1.0f / DLSC);
        ol[k] += (wl - ol[k]) * wob_mix; orr[k] += (wr - orr[k]) * wob_mix;
        w = (w + 1) & (WBN - 1);
      }
      wob_w = w; if (wob_fill < WBN) wob_fill += FP_SUB;
      if (!wob_on && wob_mix < 0.002f) { wob_mix = 0; wob_fill = 0; wob_d = 0; }
    }

    /* CRUSH */
    if (crush_on || crush_mix > 0) {
      float step = (0.03f + (1.0f - depth) * 0.25f) * (48000.0f * ISR), qn = 6.0f + (1.0f - depth) * 26.0f, iq = 1.0f / qn, tgt = crush_on ? 1.0f : 0.0f;
      for (int k = 0; k < FP_SUB; k++) {
        crush_mix += (tgt - crush_mix) * 0.004f;
        crush_cnt += step;
        if (crush_cnt >= 1) { crush_cnt -= 1; crush_hold[0] = (float)(int)(ol[k] * qn) * iq; crush_hold[1] = (float)(int)(orr[k] * qn) * iq; }
        ol[k] += (crush_hold[0] - ol[k]) * crush_mix; orr[k] += (crush_hold[1] - orr[k]) * crush_mix;
      }
      if (!crush_on && crush_mix < 0.002f) crush_mix = 0;
    }

    /* LOWPASS, HIPASS */
    lp_cut += (lp_target - lp_cut) * fcoef; hp_cut += (hp_target - hp_cut) * fcoef;
    /* each filter fades in over a few milliseconds from a line at rest, and out again before it rests: no step where
       it comes and goes */
    if (lp_cut < 18000.0f || lp_mix > 0.0f) {
      svfc c; svf_set(&c, lp_cut, 1.3f);
      float a1 = lpf[0].ic1, a2 = lpf[0].ic2, b1_ = lpf[1].ic1, b2_ = lpf[1].ic2, v1, v2, m = lp_mix, dm = lp_cut < 18000.0f ? xfade : -xfade;
      for (int k = 0; k < FP_SUB; k++) {
        m = f_clamp(m + dm, 0.0f, 1.0f);
        SVF_STEP(a1, a2, c, ol[k], v1, v2); ol[k] += (v2 - ol[k]) * m; SVF_STEP(b1_, b2_, c, orr[k], v1, v2); orr[k] += (v2 - orr[k]) * m;
      }
      lp_mix = m;
      lpf[0].ic1 = snap0(a1); lpf[0].ic2 = snap0(a2); lpf[1].ic1 = snap0(b1_); lpf[1].ic2 = snap0(b2_);
      if (m <= 0.0f) lpf[0].ic1 = lpf[0].ic2 = lpf[1].ic1 = lpf[1].ic2 = 0;
    }
    if (hp_cut > 25.0f || hp_mix > 0.0f) {
      svfc c; svf_set(&c, hp_cut, 1.1f);
      float a1 = hpf[0].ic1, a2 = hpf[0].ic2, b1_ = hpf[1].ic1, b2_ = hpf[1].ic2, v1, v2, m = hp_mix, dm = hp_cut > 25.0f ? xfade : -xfade;
      for (int k = 0; k < FP_SUB; k++) {
        m = f_clamp(m + dm, 0.0f, 1.0f);
        SVF_STEP(a1, a2, c, ol[k], v1, v2); ol[k] -= (c.k * v1 + v2) * m; SVF_STEP(b1_, b2_, c, orr[k], v1, v2); orr[k] -= (c.k * v1 + v2) * m;
      }
      hp_mix = m;
      hpf[0].ic1 = snap0(a1); hpf[0].ic2 = snap0(a2); hpf[1].ic1 = snap0(b1_); hpf[1].ic2 = snap0(b2_);
      if (m <= 0.0f) hpf[0].ic1 = hpf[0].ic2 = hpf[1].ic1 = hpf[1].ic2 = 0;
    }

    /* GATE, PUMP: on the beat the first loop made */
    if (gate_on || pump_on || gate_g < 0.999f || pump_g < 0.999f) {
      uint32_t c = blk_beat0 + (uint32_t)o, per = M > 0 ? (uint32_t)M : (uint32_t)(int32_t)beat_len;
      uint32_t x = c % per;
      if (M > 0) x = (x * (uint32_t)fp_st.beats) % per;
      float iper = (M > 0 ? (float)fp_st.beats : 1.0f) / (float)per, ph = (float)x / (float)per;
      /* PUMP's DEPTH: left of the middle a light, quick dip (40 %, back within a quarter of the beat), right of it
         the full pump (all the way down on the beat, back only by the next). In the middle, as before. */
      float gdep = 1.0f - (0.6f + 0.4f * depth), pdep = 0.7f + 0.3f * depth - (depth < 0.5f ? 0.6f * (0.5f - depth) : 0.0f);
      float pu = depth > 0.5f ? (depth - 0.5f) * 2.0f : 0.0f, pq = depth < 0.5f ? (0.5f - depth) * 2.0f : 0.0f, gg = gate_g, pg = pump_g;
      for (int k = 0; k < FP_SUB; k++) {
        float gt = 1, pt = 1;
        if (gate_on) { float p4 = ph * 4.0f; p4 -= (float)(int)p4; gt = p4 < 0.5f ? 1.0f : gdep; }
        if (pump_on) {                                  /* (ducked on the beat, back by the next) */
          float e = 1.0f - ph, sh = e * e;
          if (pu > 0.0f) { sh += (e - sh) * pu; pt = 1.0f - pdep * sh; }
          else if (pq > 0.0f) { float e8 = sh * sh; e8 *= e8; sh += (e8 - sh) * pq; pt = 1.0f - pdep * sh; }
          else pt = 1.0f - pdep * e * e;
        }
        gg += (gt - gg) * 0.01f; pg += (pt - pg) * 0.01f;
        ol[k] *= gg * pg; orr[k] *= gg * pg;
        ph += iper; if (ph >= 1) ph -= 1;
      }
      gate_g = gg; pump_g = pg;
    }

    /* drive, volume, and never past the ends */
#ifdef FP_OUTPUT                                       /* (a build with an output stage of its own: FP_OUTPUT(l, r, n)) */
    FP_OUTPUT(ol, orr, FP_SUB);
    for (int k = 0; k < FP_SUB; k++) { float a = f_abs(ol[k]), b = f_abs(orr[k]); if (b > a) a = b; if (a > opk) opk = a; }
    (void)drive; (void)outg;
#else
    for (int k = 0; k < FP_SUB; k++) {
      float yl = f_tanh(ol[k] * drive) * outg, yr = f_tanh(orr[k] * drive) * outg;
      if (yl > 1) yl = 1; if (yl < -1) yl = -1; if (yr > 1) yr = 1; if (yr < -1) yr = -1;
      ol[k] = yl; orr[k] = yr;
      float a = yl < 0 ? -yl : yl; if (a > opk) opk = a;
    }
#endif
  }

  /* ---- for the screen ----------------------------------------------------------------------------------------- */
  int nv = 0;
  for (int i = 0; i < FP_VOICES; i++) {
    const vrender *v = &V[i].r;
    if (v->on) nv++;
    fp_st.v_part[i] = v->on ? v->part : -1; fp_st.v_gen[i] = vgen[i]; fp_st.v_loop[i] = v->loop; fp_st.v_note[i] = v->note;
    int kitv = v->kind == K_DRUM || (v->kind == K_SMP && v->s && v->s->cat == CAT_DRUMS);
    fp_st.v_pitch[i] = (kitv ? (float)v->note : v->note_cur) + v->bend * PR[v->part].glide;
    fp_st.v_press[i] = v->autop ? v->press : v->press_t; fp_st.v_slide[i] = fp_prm.slide_knob ? v->slide + (PR[v->part & 3].slide - 1.0f) : v->slide; fp_st.v_amp[i] = v->env * (v->kind == K_DRUM ? 1.0f : v->g * 3.0f);
  }
  fp_st.voices = nv;
  for (int i = 0; i < FP_PARTS; i++) {
    const part_t *p = &PP[i];
    fp_st.state[i] = p->state; fp_st.len[i] = p->L; fp_st.takes[i] = p->ntakes; fp_st.redo[i] = p->nredo; fp_st.target[i] = p->target;
    fp_st.events[i] = p->nev; fp_st.rec_frames[i] = rec_open(p) ? (int32_t)(clk - p->rec_c0) : 0;
    if (p->L) {                                      /* where its own loop is: from its top, which need not be the first loop's */
      uint32_t d = clk - p->top;
      if (d >= 0x40000000u) { PP[i].top += d / (uint32_t)p->L * (uint32_t)p->L; d = clk - p->top; }   /* (the top keeps up with the clock) */
      fp_st.pos[i] = (int32_t)(d % (uint32_t)p->L);
    } else fp_st.pos[i] = 0;
    float pk = b0->pk[i] > b1->pk[i] ? b0->pk[i] : b1->pk[i];
    fp_st.peak[i] = pk > fp_st.peak[i] ? pk : fp_st.peak[i] * 0.82f;
  }
  for (int i = 0; i < FP_PARTS; i++) {
    const field_t *f = &FD[i];
    for (int k = 0; k < f->n; k++) { fp_st.f_note[i][k] = f->note[k]; fp_st.f_w[i][k] = f->w[k]; }
    fp_st.f_n[i] = f->n; fp_st.f_steps[i] = f->steps; fp_st.f_step[i] = f->n && (running || !M) ? f->k : -1;
  }
  if (M > 0) { int32_t r = (int32_t)(clk - origin) % M; fp_st.m_pos = r < 0 ? r + M : r; } else fp_st.m_pos = 0;
  fp_st.master_len = M; fp_st.running = running; fp_st.fx_active = (int32_t)mask; fp_st.ev_free = ch_nfree * FP_EV_CHUNK;
  fp_st.out_peak = opk > fp_st.out_peak ? opk : fp_st.out_peak * 0.85f;
  fp_st.blocks++;
}
