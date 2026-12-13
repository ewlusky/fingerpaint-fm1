/* FINGERPAINT for the FM-1 – the pad's own settings (see fpm_pad.h).
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 * The bit packing, the checksum and the message layouts follow ROLI's roli_blocks_basics (ISC, (c) 2020 ROLI Ltd). */
#include "fpm_pad.h"

fpad_state_t fpad;
void (*fpad_hook)(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t ms);

/* ROLI's config item numbers (roli_BlockConfigId.h): MPE 2 (0 multi-channel, 1 MPE, 2 single channel), the fingers'
 * channels 0..1, bend range 3, the slide controller 6 and its mode 7 (0 absolute, 1 relative unipolar, 2 relative
 * bipolar: measured from where the finger landed, 64 there), fixed velocity 15, the sensitivities 10..14 (strike,
 * glide, slide, press, lift), scale 22 (ROLI's own list), hide mode 23 (only the scale's notes laid out), the key 5 (the
 * Lightpad's "transpose": 27 is a key item the Lightpad never reads), octave 4, the grid 20 (1, 2, 4, 5 pads a side;
 * the side button steps it). The Lightpad's program reads 4, 5, 20, 22 and 23 every frame and redraws. */
const uint8_t FPAD_ID[FPAD_N] = { 2, 0, 1, 3, 6, 7, 15, 10, 11, 12, 13, 14, 22, 23, 5, 4, 20 };

static int32_t want[FPAD_N], sent[FPAD_N];
static uint8_t have_want[FPAD_N];
#define NOT_SENT (-2000)
static uint32_t t_tx, t_link, t_ping, t_grid_set, t_ask_grid, t_heard, t_first_ask, t_btn;
static int api, asks_unanswered, checked;

/* ---- the encoder ------------------------------------------------------------------------------------------------ */
typedef struct { uint8_t b[20]; int n, bits; } bw;
static void put(bw *w, uint32_t v, int n)            /* the low n bits of v, low bits first, 7 to a byte */
{
  while (n > 0) {
    if (!w->bits) w->b[w->n++] = 0;
    int take = 7 - w->bits; if (take > n) take = n;
    w->b[w->n - 1] |= (uint8_t)((v & ((1u << take) - 1u)) << w->bits);
    v >>= take; n -= take; w->bits += take; if (w->bits >= 7) w->bits = 0;
  }
}
static uint8_t cks(const uint8_t *p, int n)
{
  uint8_t c = (uint8_t)n;
  for (int i = 0; i < n; i++) c = (uint8_t)(c + c * 2 + p[i]);
  return c & 0x7F;
}
static int wrap(const bw *w, uint8_t *out)            /* index 0: the block the host is plugged into (the pad itself) */
{
  static const uint8_t H[6] = { 0xF0, 0x00, 0x21, 0x10, 0x77, 0x00 };
  int n = 0;
  for (int i = 0; i < 6; i++) out[n++] = H[i];
  for (int i = 0; i < w->n; i++) out[n++] = w->b[i];
  out[n++] = cks(w->b, w->n);
  out[n++] = 0xF7;
  return n;
}
int fpad_enc_set(int item_id, int32_t v, uint8_t *out)
{
  bw w = { { 0 }, 0, 0 };
  put(&w, 0x10, 7); put(&w, 0, 4); put(&w, (uint32_t)item_id, 8); put(&w, (uint32_t)v, 32);
  return wrap(&w, out);
}
int fpad_enc_ask(int item_id, uint8_t *out)
{
  bw w = { { 0 }, 0, 0 };
  put(&w, 0x10, 7); put(&w, 1, 4); put(&w, 0, 32); put(&w, (uint32_t)item_id, 8);
  return wrap(&w, out);
}
int fpad_enc_cmd(int cmd, uint8_t *out)
{
  bw w = { { 0 }, 0, 0 };
  put(&w, 0x01, 7); put(&w, (uint32_t)cmd, 9);
  return wrap(&w, out);
}

/* ---- what we want ----------------------------------------------------------------------------------------------- */
int fpad_scale_id(int sc)                            /* MAJOR MINOR DORIAN PHRYGIAN MIXOLYD HARM MIN PENTA MAJ PENTA MIN BLUES CHROMATIC */
{
  static const uint8_t R[10] = { 0, 1, 7, 8, 10, 2, 4, 5, 6, 18 };
  return sc >= 0 && sc < 10 ? R[sc] : 18;
}
void fpad_want(int item, int32_t v)
{
  if (item < 0 || item >= FPAD_N) return;
  want[item] = v; have_want[item] = 1;
}
/* FEEL: SOFT lets light touches count, MEDIUM is about ROLI's own, FIRM wants a heavier hand. On the Lightpad a LOWER
 * strike, press or slide value is the MORE sensitive end (127 = the most force for full scale: ROLI's Dashboard manual
 * and curves, HIMMEL's measurements on a Lightpad M 1.1.0); glide and lift go the usual way. So the press comes down for
 * SOFT (pressure rises sooner on a light touch: brighter trails, and the soft-landing strike reads it); the strike stays
 * at 127, the widest range, because Evan's normal hits already reach 127 there (pad runs 2 and 3, 12-10): lower would
 * only make more of them max out. The program's curve and floor do the rest (fgrid_touch). */
void fpad_feel(int feel)
{
  static const uint8_t S[3] = { 127, 127, 127 }, P[3] = { 40, 64, 100 }, L[3] = { 127, 100, 72 };
  int f = feel < 0 ? 0 : feel > 2 ? 2 : feel;
  fpad_want(FPAD_SENS_STRIKE, S[f]); fpad_want(FPAD_SENS_PRESS, P[f]); fpad_want(FPAD_SENS_LIFT, L[f]);
}
static void defaults(void)
{
  fpad_want(FPAD_MPE, 1); fpad_want(FPAD_CH_LO, 2); fpad_want(FPAD_CH_HI, 16); fpad_want(FPAD_BEND, 48);
  fpad_want(FPAD_SLIDE_CC, 74); fpad_want(FPAD_SLIDE_MODE, 2); fpad_want(FPAD_FIXED_VEL, 0);
  /* (slide, relative: full scale when the finger has moved slide/127 of the surface's height of 2, so 48 is about a
     pad of the 5 x 5 either way; the Lightpad's program divides by it: lower is quicker) */
  fpad_want(FPAD_SENS_GLIDE, 100); fpad_want(FPAD_SENS_SLIDE, 48);
  if (!have_want[FPAD_SENS_STRIKE]) fpad_feel(0);
}

void fpad_link(int on, uint32_t ms)
{
  defaults();
  for (int i = 0; i < FPAD_N; i++) { sent[i] = NOT_SENT; fpad.got[i] = FPAD_UNKNOWN; }
  fpad.linked = on; fpad.answers = FPAD_ASK_NOT_YET; fpad.set_done = 0;
  api = 0; asks_unanswered = 0; checked = 0;
  t_link = ms; t_tx = ms; t_ping = ms; t_ask_grid = ms; t_heard = ms; t_first_ask = 0; t_btn = ms - 10000u;
}

void fpad_api(void) { api = 1; asks_unanswered = 0; }   /* ROLI's API mode was asked for (fpm_grid.c): keep pinging */

/* ---- what goes out ---------------------------------------------------------------------------------------------- */
#define GAP_MS 25u                                   /* (one message a connection event or two: the link's room is the fingers') */
#define FIRST_MS 600u                                /* after the link: let the pad and the link settle */
int fpad_next(uint32_t ms, uint8_t *out)
{
  if (!fpad.linked || ms - t_link < FIRST_MS || ms - t_tx < GAP_MS) return 0;
  int n = 0;
  if (api && ms - t_ping >= 1000u) { n = fpad_enc_cmd(3, out); t_ping = ms; }      /* API mode lasts 5 s without a ping */
  for (int i = 0; i < FPAD_N && !n; i++)
    if (have_want[i] && want[i] != sent[i]) {
      n = fpad_enc_set(FPAD_ID[i], want[i], out);
      sent[i] = want[i];
      if (i == FPAD_GRID) t_grid_set = ms;
    }
  if (!n && !fpad.set_done) fpad.set_done = 1;
  if (!n && fpad.answers != FPAD_ASK_NO) {
    /* read back: once what decides whether the fingers express (MPE, the slide's mode), then the grid four times a second,
       which is how the side button shows */
    static const uint8_t CHECK[3] = { FPAD_MPE, FPAD_SLIDE_MODE, FPAD_BEND };
    if (checked < 3) { n = fpad_enc_ask(FPAD_ID[CHECK[checked]], out); checked++; }
    else if (ms - t_ask_grid >= 250u) { n = fpad_enc_ask(FPAD_ID[FPAD_GRID], out); t_ask_grid = ms; }
    if (n) {
      if (!t_first_ask) t_first_ask = ms;
      asks_unanswered++;
      /* a pad that answers nothing: ROLI's API mode (what ROLI Dashboard runs in), then give up asking */
      if (fpad.answers == FPAD_ASK_NOT_YET && asks_unanswered > 6 && ms - t_first_ask > 1500u) {
        if (!api) { api = 1; n = fpad_enc_cmd(0, out); t_ping = ms; asks_unanswered = 0; t_first_ask = ms; checked = 0; }
        else { fpad.answers = FPAD_ASK_NO; n = 0; }
      }
    }
  }
  if (n) { t_tx = ms; fpad.sent_n = fpad.sent_n + 1u; }
  return n;
}

/* ---- what comes in ---------------------------------------------------------------------------------------------- */
typedef struct { const uint8_t *d; int n, i, b; } br;
static uint32_t get(br *r, int n)
{
  uint32_t v = 0; int s = 0;
  while (n > 0 && r->i < r->n) {
    int take = 7 - r->b; if (take > n) take = n;
    v |= (uint32_t)((r->d[r->i] >> r->b) & ((1u << take) - 1u)) << s;
    s += take; n -= take; r->b += take;
    if (r->b >= 7) { r->b = 0; r->i++; }
  }
  return v;
}
static int left(const br *r) { return (r->n - r->i) * 7 - r->b; }

static void config(int id, int32_t v, uint32_t ms)
{
  for (int i = 0; i < FPAD_N; i++) {
    if (FPAD_ID[i] != id) continue;
    int32_t was = fpad.got[i];
    fpad.got[i] = v;
    /* the grid changed and we did not change it (nor lately): the side button. It is put back by whatever the player
       wants next (fpad_want), and sent again either way */
    if (i == FPAD_GRID && sent[i] != NOT_SENT && v != sent[i] && ms - t_grid_set > 700u && ms - t_btn > 700u) {
      fpad.side_n = fpad.side_n + 1u; t_btn = ms; sent[i] = NOT_SENT;
    } else if (i != FPAD_GRID && sent[i] != NOT_SENT && v != sent[i] && was != FPAD_UNKNOWN) {
      sent[i] = NOT_SENT;                            /* changed behind our back (another app): set it again */
    }
  }
}
void fpad_rx(const uint8_t *m, int n, uint32_t ms)
{
  if (n < 13 || m[0] != 0xF0 || m[1] || m[2] != 0x21 || m[3] != 0x10 || m[4] != 0x77 || m[n - 1] != 0xF7 || !(m[5] & 0x40)) return;
  if (cks(m + 6, n - 8) != m[n - 2]) return;
  br r = { m + 6, n - 8, 0, 0 };
  get(&r, 32);                                       /* (the pad's time) */
  fpad.heard_n = fpad.heard_n + 1u; t_heard = ms;
  while (left(&r) >= 7) {
    int t = (int)get(&r, 7);
    if (!t) break;
    if (t == 0x02) { uint32_t c = get(&r, 10); if (fpad_hook) fpad_hook(t, c, 0, 0, ms); }   /* a packet acknowledged */
    else if (t == 0x20 || t == 0x21) {               /* a button, in API mode: the side button down / up */
      get(&r, 5); uint32_t id = get(&r, 12);
      if (t == 0x20 && ms - t_btn > 150u) { fpad.side_n = fpad.side_n + 1u; t_btn = ms; }
      if (fpad_hook) fpad_hook(t, id, 0, 0, ms);
    } else if (t == 0x18) {                          /* a setting: 4 = its value with its range, 0 = its value */
      int cmd = (int)get(&r, 4);
      if (cmd == 4) { int id = (int)get(&r, 8); int32_t v = (int32_t)get(&r, 32); get(&r, 32); get(&r, 32); config(id, v, ms); }
      else if (cmd == 0) { int id = (int)get(&r, 8); int32_t v = (int32_t)get(&r, 32); config(id, v, ms); }
      else if (cmd != 7 && cmd != 9) break;
      if (fpad.answers != FPAD_ASK_YES) fpad.answers = api ? FPAD_ASK_API : FPAD_ASK_YES;
      asks_unanswered = 0;
    } else if (t == 0x28) {                          /* a program's event (FINGERPAINT GRID: fpm_grid.c) */
      uint32_t a = get(&r, 32), b = get(&r, 32), c = get(&r, 32);
      if (fpad_hook) fpad_hook(t, a, b, c, ms);
    }
    else break;                                      /* topology, version, name, touches: not ours */
  }
}
