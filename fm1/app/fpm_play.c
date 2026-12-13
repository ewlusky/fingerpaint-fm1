/* FINGERPAINT for the FM-1 – the player: what a finger on the pad, a key and a loop button mean in each way to play.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * The same rules as the VIBE FM firmware's control flow, for the FM-1's panel: an MPE pad gives a finger a MIDI channel
 * (its glide is the channel's pitch bend, its pressure the channel pressure, its slide controller 74); the keys play
 * notes or, in PAINT and while FX is held, are the loop pedal (black keys) and the sixteen effects (white keys).
 * In FIELD the pad and the keys play as in DUO, and every note they play is painted into its part's field.
 * No hardware, no `double`, no maths library. See fpm_play.h for who calls what. */
#include "fpm_play.h"

fpp_set_t fpp_set;
fpp_state_t fpp_st;
const char *const FPP_MODE_NAME[FPM_MODES] = { "DUO", "PAINT", "SHAPE", "SHAPE FX", "FIELD" };
const char *const FPP_KEY_NAME[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
const char *const FPP_SCALE_NAME[FPP_SCALES] = { "MAJOR", "MINOR", "DORIAN", "PHRYGIAN", "MIXOLYD", "HARM MIN", "PENTA MAJ", "PENTA MIN", "BLUES", "CHROMATIC" };
const char *const FPP_LAYOUT_NAME[LY_N] = { "5x5 IN KEY", "5x5 ALL NOTES", "4x4", "2x2", "1x1" };
static const uint8_t SC_N[FPP_SCALES] = { 7, 7, 7, 7, 7, 7, 5, 5, 6, 12 };
static const uint8_t SC_IV[FPP_SCALES][12] = { { 0, 2, 4, 5, 7, 9, 11 }, { 0, 2, 3, 5, 7, 8, 10 }, { 0, 2, 3, 5, 7, 9, 10 }, { 0, 1, 3, 5, 7, 8, 10 },
  { 0, 2, 4, 5, 7, 9, 10 }, { 0, 2, 3, 5, 7, 8, 11 }, { 0, 2, 4, 7, 9 }, { 0, 3, 5, 7, 10 }, { 0, 3, 5, 6, 7, 10 }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } };

static float SR = 44100.0f;
static uint32_t now;                                 /* frames since the start; it goes round, only differences count */
static int mode_now, sel, fxbtn, fx_used;
static int fx_layer, fx_layer_used;                  /* 1.4: the pad's side button held (PE_SIDE_HOLD): its squares are the effects */
static uint32_t fx_t0;
static int lay_now = LY_KEY, lay5 = LY_KEY, follow_off, grid_prev, mpe_prev;
static float bend_learned = 48.0f;

static float f_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ================================================================ messages for the screen ======================== */
static void say(int code, int arg) { fpp_st.say_arg = arg; fpp_st.say = code; fpp_st.say_n = fpp_st.say_n + 1u; }
void fpp_say_text(int code, int arg, const char **a, const char **b)
{
  static const char *const PART[FP_PARTS] = { "PART 1", "PART 2", "PART 3", "PART 4" };
  static const char *const T[SAY_COUNT][2] = {
    { "", "" }, { 0, "MUTED" }, { 0, "ON" }, { "LOOP MEMORY", "FULL" }, { "8 LAYERS", "TAKE ONE OFF" }, { "NO LAYER", "TO TAKE OFF" },
    { "TAKE", "CANCELLED" }, { "LAYER", "TAKEN OFF" }, { "LAYER", "BACK" }, { "NOTHING", "TO BRING BACK" }, { 0, "CLEARED" },
    { 0, "IS EMPTY" }, { "CLEAR ALL?", "FX+PLAY AGAIN" }, { "ALL LOOPS", "CLEARED" }, { 0, "LATCHED" }, { 0, "OFF" },
    { "EFFECTS", "OFF" }, { "MEMORY FULL", "LOOP CLOSED" }, { "PAD GRID", 0 }, { "PAD GRID", "SET IT IN SETUP" }, { "LOOPS", "PLAY" },
    { "LOOPS", "STOP" }, { "NO LOOPS", "YET" }, { 0, "FIELD CLEARED" }, { 0, 0 }, { "SUSTAIN", 0 } };
  if (code < 0 || code >= SAY_COUNT) code = SAY_NONE;
  *a = T[code][0]; *b = T[code][1];
  if (!*a) *a = code == SAY_LATCHED || code == SAY_LATCH_OFF ? FP_FX_NAME[arg & (FP_FX - 1)] : PART[arg & 3];
  if (code == SAY_SIDE) *b = fp_sound_name(fp_prm.part[arg & 3].sound);
  else if (code == SAY_SUSTAIN) *b = arg ? "HELD" : "OFF";
  else if (!*b) *b = FPP_LAYOUT_NAME[arg < 0 || arg >= LY_N ? 0 : arg];
}

/* ================================================================ the panel's events (main loop -> here) ========= */
#define PQN 128
static volatile uint32_t pq[PQN];
static volatile uint32_t pqw, pqr;
void fpp_post(int ev, int a, int b)
{
  uint32_t w = pqw, used = w - pqr;
  if (used >= PQN || (ev == PE_KPRESS && used >= PQN / 2)) return;   /* (nearly full: a lean may be lost, a key never) */
  pq[w % PQN] = (uint32_t)(ev & 255) | (uint32_t)(a & 255) << 8 | (uint32_t)(b & 255) << 16;
  pqw = w + 1u;
}

/* ================================================================ parts and sounds ================================ */
static int sound_of(int part) { return fp_prm.part[part & 3].sound; }
static int is_drums(int part) { return fp_sound_is_drums(sound_of(part)); }
static void select_part(int t) { sel = t < 0 ? 0 : t >= FP_PARTS ? FP_PARTS - 1 : t; fp_sel = sel; }
int fpp_keys_part(void) { int k = fpp_set.keys_part; return k >= 1 && k <= FP_PARTS ? k - 1 : sel; }

/* ================================================================ the punch-in effects ============================ */
enum { FS_KEYS, FS_SURF, FS_COUNT };                 /* held by: the keys, the pad's squares */
static uint32_t fx_src[FS_COUNT], fx_latch;
/* how deep the effects go while a finger or a key presses on them: from FX DEPTH up, the harder the deeper (a light
   touch is DEPTH itself: an effect is always heard) */
static float fx_live_of(float p) { float d = f_clamp(fp_prm.fx_depth, 0.0f, 1.0f); return d + (1.0f - d) * f_clamp(p, 0.0f, 1.0f); }
static void fx_publish(void) { fp_fx_mask = fx_latch | fx_src[FS_KEYS] | fx_src[FS_SURF]; fpp_st.fx_latch = fx_latch; }
/* a double tap on an effect's key latches it, like a pocket operator's held punch; again: it lets go */
static uint32_t fx_t_dn[FP_FX], fx_t_up[FP_FX];
static uint8_t fx_was_up[FP_FX];
static void fx_tap(int i, int down)
{
  uint32_t win = (uint32_t)(int32_t)(SR * 0.3f);
  if (down) {
    if (fx_was_up[i] && now - fx_t_up[i] < win && fx_t_up[i] - fx_t_dn[i] < win) {
      fx_latch ^= 1u << i; say((fx_latch >> i) & 1u ? SAY_LATCHED : SAY_LATCH_OFF, i);
      fx_was_up[i] = 0;
    }
    fx_t_dn[i] = now;
  } else { fx_t_up[i] = now; fx_was_up[i] = 1; }
}
static void fx_hold(int src, int i, int down)
{
  if (i < 0 || i >= FP_FX) return;
  if (down) fx_src[src] |= 1u << i; else fx_src[src] &= ~(1u << i);
  if (src == FS_KEYS) fx_tap(i, down);
  if (!fx_src[FS_KEYS] && !fx_src[FS_SURF]) fp_fx_live = -1.0f;
  fx_publish();
}

/* ================================================================ the loop buttons ================================ */
static int memory_short(void) { return fp_st.ev_free < 2 * FP_EV_CHUNK; }
static void mute_toggle(int t) { int m = !fp_prm.part[t].mute; fp_prm.part[t].mute = m; say(m ? SAY_MUTED : SAY_UNMUTED, t); }
static void part_cycle(int t)
{
  int st = fp_st.state[t];
  if (st == PS_PLAY && fp_st.takes[t] >= FP_TAKES) { say(SAY_8_LAYERS, t); return; }
  if ((st == PS_PLAY || st == PS_EMPTY) && memory_short()) { say(SAY_MEMORY_FULL, t); return; }   /* a new layer: is there room for one? */
  if (fp_prm.part[t].mute) fp_prm.part[t].mute = 0;
  fp_send_audio(C_REC, t, 0, 0, 0, 0);
}
static void part_undo(int t)
{
  int st = fp_st.state[t];
  if (!fp_st.takes[t]) { say(SAY_NOTHING_OFF, t); return; }
  fp_send_audio(C_UNDO, t, 0, 0, 0, 0);
  say(st == PS_REC || st == PS_DUB ? SAY_TAKE_CANCELLED : SAY_LAYER_OFF, t);
}
static void part_redo(int t)
{
  if (fp_st.redo[t] > 0) { fp_send_audio(C_REDO, t, 0, 0, 0, 0); say(SAY_LAYER_BACK, t); } else say(SAY_NOTHING_BACK, t);
}
static void part_clear(int t)                          /* the field first, when it has one: what plays by dice goes, what was recorded stays */
{
  int paint = fp_st.f_n[t] > 0, loop = fp_st.state[t] != PS_EMPTY;
  if (!paint && !loop) { say(SAY_PART_EMPTY, t); return; }
  fp_send_audio(C_CLEAR, t, paint && loop, 0, 0, 0);
  say(paint ? SAY_FIELD_CLEARED : SAY_PART_CLEARED, t);
}
static void play_stop(void)
{
  if (fp_st.running && fp_st.master_len > 0) { fp_send_audio(C_STOP, 0, 0, 0, 0, 0); say(SAY_STOP, 0); }
  else if (fp_st.master_len > 0) { fp_send_audio(C_PLAY, 0, 0, 0, 0, 0); say(SAY_PLAY, 0); }
  else say(SAY_NO_LOOPS, 0);
}
/* tap = record / play / a new layer; held a second = take the last layer off. A playing part waits for the button to
   come up before it starts a layer, so a hold never records one. */
typedef struct { uint8_t down, fired, defer; uint32_t t0; } holdk;
static holdk hold_part[FP_PARTS];
static void part_button(int t, int down)
{
  if (t < 0 || t >= FP_PARTS) return;
  holdk *h = &hold_part[t];
  if (down) {
    select_part(t);
    h->down = 1; h->fired = 0; h->t0 = now;
    h->defer = fp_st.state[t] == PS_PLAY;
    if (!h->defer) part_cycle(t);
  } else if (h->down) {
    if (h->defer && !h->fired) part_cycle(t);
    h->down = 0;
  }
}
static uint32_t clear_all_t; static int clear_all_arm;
static void hold_tick(void)
{
  static uint8_t open[FP_PARTS];
  for (int t = 0; t < FP_PARTS; t++) {
    holdk *h = &hold_part[t];
    if (h->down && !h->fired && now - h->t0 >= (uint32_t)(int32_t)SR) { h->fired = 1; part_undo(t); }
    int o = fp_st.state[t] == PS_REC || fp_st.state[t] == PS_DUB;       /* a layer that ran out of room closed itself */
    if (open[t] && !o && memory_short()) say(SAY_FULL_CLOSED, t);
    open[t] = (uint8_t)o;
  }
  if (clear_all_arm && now - clear_all_t > (uint32_t)(int32_t)(SR * 2.5f)) clear_all_arm = 0;
}

/* ================================================================ touches ========================================= */
/* A touch is one finger on the pad or one key. Each gets a slot; the engine is told when it begins, how it moves and
   when it ends. */
enum { SRC_KEYS = 1, SRC_KEYB, SRC_MPE };           /* the FM-1's keys, a keyboard on MIDI, a finger on the pad */
typedef struct { uint8_t on, src, ch, key, part, autop, drums, sus; uint32_t age; float lift; } ctouch;
static ctouch CT[FP_TOUCH];
static uint32_t ct_age;
static int sustain;                                  /* ARP held: what lets go rings on until ARP comes up */

static int ct_find(int src, int ch, int key)
{
  for (int i = 0; i < FP_TOUCH; i++) if (CT[i].on && CT[i].src == src && CT[i].ch == ch && CT[i].key == key) return i;
  return -1;
}
static void ct_off(int s, float lift)
{
  if (s < 0 || !CT[s].on) return;
  CT[s].on = 0; CT[s].sus = 0;
  fp_send_audio(C_OFF, s, 0, 0, lift, 0);
}
static void ct_let_go(int s, float lift)             /* a finger or a key lets go: under SUSTAIN the note rings on */
{
  if (s < 0 || !CT[s].on) return;
  if (sustain) { CT[s].sus = 1; CT[s].lift = lift; return; }
  ct_off(s, lift);
}
static void sustain_set(int on)
{
  sustain = on;
  if (!on) for (int i = 0; i < FP_TOUCH; i++) if (CT[i].on && CT[i].sus) ct_off(i, CT[i].lift);
}
static int ct_on(int src, int ch, int key, int note, int part, float vel, int autop)   /* key: who it is; note: what it plays */
{
  int s = ct_find(src, ch, key);
  if (s < 0) {
    for (int i = 0; i < FP_TOUCH && s < 0; i++) if (!CT[i].on) s = i;
    if (s < 0) { uint32_t old = 0; s = 0; for (int i = 0; i < FP_TOUCH; i++) if (ct_age - CT[i].age > old) { old = ct_age - CT[i].age; s = i; } }
  }
  ctouch *t = &CT[s];
  t->on = 1; t->sus = 0; t->src = (uint8_t)src; t->ch = (uint8_t)ch; t->key = (uint8_t)key; t->part = (uint8_t)part; t->autop = (uint8_t)autop;
  t->drums = (uint8_t)is_drums(part); t->age = ++ct_age;
  /* FIELD: what is played is painted as well, into the field of the part it plays */
  fp_send_audio(C_ON, s, part, note < 0 ? 0 : note > 127 ? 127 : note, f_clamp(vel, 0.01f, 1.0f),
                (float)((autop ? ON_AUTO : 0) | (mode_now == FPM_FIELD ? ON_PAINT : 0)));
  return s;
}

/* ---- the FM-1's keys ---------------------------------------------------------------------------------------------- */
/* The keys as the loop pedal (PAINT, or FX held): the sixteen white keys are the sixteen effects, in their order; the
   black keys, from the left: the four parts' loop buttons, their four mutes, take a layer off, bring it back, play /
   stop. */
static const uint8_t WHITE[16] = { 0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26 };
static const uint8_t BLACK[11] = { 1, 3, 5, 8, 10, 13, 15, 17, 20, 22, 25 };
int fpp_key_job(int k)
{
  for (int i = 0; i < 16; i++) if (WHITE[i] == k) return JOB_FX + i;
  for (int i = 0; i < 11; i++) if (BLACK[i] == k) return i;
  return JOB_PLAY;
}
int fpp_keys_are_jobs(void) { return mode_now == FPM_PAINT || fxbtn; }
int fpp_key_note(int k)
{
  int n = is_drums(fpp_keys_part()) ? 36 + k : 53 + k + 12 * fpp_set.octave;   /* a kit: the lowest key is its first drum */
  return n < 0 ? 0 : n > 127 ? 127 : n;
}
static uint8_t key_job[FPP_KEYS];                    /* what a held key is doing: 0 a note, else its job + 1 */
static float key_rest(const ctouch *t) { return t->drums ? 0.2f : 0.72f; }   /* how hard a key that only rests is pressed */
static void key_event(int k, int vel)
{
  if (k < 0 || k >= FPP_KEYS) return;
  if (!vel) {
    int j = key_job[k]; key_job[k] = 0;
    if (j) {
      j--;
      if (j < JOB_MUTE) part_button(j, 0); else if (j >= JOB_FX) fx_hold(FS_KEYS, j - JOB_FX, 0);
      return;
    }
    ct_let_go(ct_find(SRC_KEYS, 0, k), 0.5f);
    return;
  }
  if (fpp_keys_are_jobs()) {
    int j = fpp_key_job(k);
    key_job[k] = (uint8_t)(j + 1); fx_used = 1;
    if (j < JOB_MUTE) part_button(j, 1);
    else if (j < JOB_UNDO) mute_toggle(j - JOB_MUTE);
    else if (j == JOB_UNDO) part_undo(sel);
    else if (j == JOB_REDO) part_redo(sel);
    else if (j == JOB_PLAY) play_stop();
    else fx_hold(FS_KEYS, j - JOB_FX, 1);
    return;
  }
  int kp = fpp_keys_part(), autop = mode_now == FPM_SHAPE || !fpp_set.key_press;   /* SHAPE: the pad's finger shapes them */
  float v = (float)vel * (1.0f / 127.0f);
  int s = ct_on(SRC_KEYS, 0, k, fpp_key_note(k), kp, v, autop);
  if (!autop) fp_send_audio(C_PRESS, s, 0, 0, key_rest(&CT[s]), 0);
  fpp_st.tm[TM_STRIKE] = v;
}
static void key_press(int k, int p)                  /* a held key leans in: louder, brighter, a roll on a kit */
{
  if (k >= 0 && k < FPP_KEYS && key_job[k] > JOB_FX) { fp_fx_live = fx_live_of((float)p * (1.0f / 127.0f)); return; }   /* (an effect's key: deeper) */
  int s = ct_find(SRC_KEYS, 0, k);
  if (s < 0 || CT[s].autop) return;
  float x = (float)p * (1.0f / 127.0f), r = key_rest(&CT[s]);
  fp_send_audio(C_PRESS, s, 0, 0, CT[s].drums ? r + 0.6f * x : r + (1.0f - r) * x, 0);
}

/* ---- a keyboard on MIDI (channel 1, or every channel with MPE off) ------------------------------------------------ */
static void keyb_note(int ch, int note, int down, float vel)
{
  if (!down) { ct_let_go(ct_find(SRC_KEYB, ch, note), 0.5f); return; }
  ct_on(SRC_KEYB, ch, note, note, fpp_keys_part(), vel, 1);
  fpp_st.tm[TM_STRIKE] = vel;
}

/* ---- the pad (MPE: a channel a finger) ----------------------------------------------------------------------------- */
typedef struct { float bend, press; int cc74, origin; uint8_t fb, fp, fs, rpn_m, rpn_l; int nheld; float ph[8]; uint32_t pt[8]; int pn; } mchan;
static mchan MC[16];
static uint8_t sfx_note[16][128];                    /* SHAPE FX: the effect a held pad punches (+1) */
static int sfx_held(int ch) { for (int n = 0; n < 128; n++) if (sfx_note[ch][n] && sfx_note[ch][n] != 255) return 1; return 0; }
static int xp_ch = -1, xp_part;                      /* SHAPE: the channel whose finger shapes the keys' notes */
static int fingers;
/* the grid: set by hand in SETUP; with a pad FINGERPAINT set up, the part's own (a kit 4 x 4, the rest 5 x 5, as NOISE
   lays its drums and its instruments out); else what the notes that come in tell (grid_follow) */
static int layout(void)
{
  int g = fpp_set.grid;
  if (fx_layer) return LY_4;
  if (g >= FPG_SET && g < FPG_SET + LY_N) return g - FPG_SET;
  if (fpp_set.pad_link) return is_drums(sel) ? LY_4 : fpp_set.pad_notes ? LY_KEY : LY_ALL;
  return lay_now;
}
void fpp_pad_wants(int32_t *grid, int32_t *hide, int32_t *key, int32_t *oct)
{
  static const int8_t G[LY_N] = { 5, 5, 4, 2, 1 };
  int ly = layout(), small = ly >= LY_4;
  *grid = G[ly]; *hide = ly == LY_KEY;
  *key = small ? 0 : fpp_set.key; *oct = small ? 0 : fpp_set.grid_oct;
}
static float bend_range(void)
{
  static const float ST[5] = { 2.0f, 12.0f, 24.0f, 48.0f, 96.0f };
  int b = fpp_set.bend;
  return b >= 1 && b <= 5 ? ST[b - 1] : bend_learned;
}
static int surf_pad(int note);
static void grid_follow(int note, int cc);
/* (from where the finger landed: a pad of the 5 x 5 is about 25 steps of the slide controller high; a little more than
   one is all the way) */
static float slide_of(const mchan *m)
{
  /* (the pad set up to measure from the touch: 64 where it landed, full scale about a pad away, so 56 steps is all the
     way; a pad that sends where the finger is on its whole surface: about 25 steps a pad, 36 is all the way) */
  float s = fpp_set.slide_abs ? (float)(m->cc74 - 64) * (1.0f / 63.0f) : m->origin < 0 ? 0.0f
          : (float)(m->cc74 - m->origin) * (fpp_set.slide_rel ? 1.0f / 56.0f : 1.0f / 36.0f);
  return s > 1 ? 1 : s < -1 ? -1 : s;
}
static void surf_note(int ch, int note, int down, float vel)
{
  mchan *m = &MC[ch];
  float *tm = (float *)fpp_st.tm;
  if (down) {
    fpp_st.mpe_seen |= 1u << ch;
    grid_follow(note, m->fs ? m->cc74 : -1);
    if (!sfx_note[ch][note] && ct_find(SRC_MPE, ch, note) < 0) { m->nheld++; fingers++; }
    m->origin = m->fs ? m->cc74 : -1;
    tm[TM_STRIKE] = vel; tm[TM_PRESS] = m->fp ? m->press : 0; tm[TM_GLIDE] = m->fb ? m->bend : 0; tm[TM_SLIDE] = slide_of(m);
    if (mode_now == FPM_SHAPEFX || fx_layer) {           /* the pad's squares, from the bottom left: the effects in their order */
      int i = surf_pad(note) % FP_FX;
      if (sfx_note[ch][note]) fx_hold(FS_SURF, sfx_note[ch][note] - 1, 0);
      sfx_note[ch][note] = (uint8_t)(i + 1); fx_hold(FS_SURF, i, 1); fx_layer_used |= fx_layer;
      fp_fx_live = fx_live_of(m->fp ? m->press : 0.0f);
      return;
    }
    if (mode_now == FPM_SHAPE) {
      if (xp_ch >= 0 && xp_ch != ch) fp_send_audio(C_GLOBAL, xp_part, 3, 0, 0, 0);
      xp_ch = ch; xp_part = fpp_keys_part(); fpp_st.shaping = 1;
      sfx_note[ch][note] = 255;                          /* (held, but neither a note nor an effect) */
      fp_send_audio(C_GLOBAL, xp_part, 1, 0, m->fp ? m->press : 0.3f, 0);
      if (m->fb) fp_send_audio(C_GLOBAL, xp_part, 0, 0, m->bend, 0);
      return;
    }
    int play = is_drums(sel) ? 36 + surf_pad(note) : note;   /* a kit: the pad's corner is its first drum */
    int s = ct_on(SRC_MPE, ch, note, play, sel, vel, 0);
    if (m->fb) fp_send_audio(C_BEND, s, 0, 0, m->bend, 0);
    if (m->fp) fp_send_audio(C_PRESS, s, 0, 0, m->press, 0);
    if (m->fs) fp_send_audio(C_SLIDE, s, 0, 0, slide_of(m), 0);
    return;
  }
  /* LIFT: how fast the finger left. A pad that does not say (a note off without its speed) is read from the pressure:
     how hard the finger still pressed a moment (60 ms) before it left. A finger that leaves slowly has let go by then. */
  float lift = vel > 0.001f ? vel : 0.5f;
  if (vel <= 0.001f && m->pn > 0) {
    uint32_t back = (uint32_t)(int32_t)(SR * 0.06f);
    float ref = -1;
    for (int k = 0; k < 8 && k < m->pn; k++) { int i = (m->pn - 1 - k) & 7; ref = m->ph[i]; if (now - m->pt[i] >= back) break; }
    if (ref >= 0) lift = f_clamp(0.2f + 1.5f * ref, 0.0f, 1.0f);
  }
  int held = sfx_note[ch][note] || ct_find(SRC_MPE, ch, note) >= 0;
  tm[TM_LIFT] = lift; tm[TM_PRESS] = 0;
  if (sfx_note[ch][note] && sfx_note[ch][note] != 255) {
    fx_hold(FS_SURF, sfx_note[ch][note] - 1, 0);
    if (!fx_src[FS_SURF]) fp_fx_live = -1.0f;
  }
  sfx_note[ch][note] = 0;
  if (ch == xp_ch && m->nheld <= 1) { fp_send_audio(C_GLOBAL, xp_part, 3, 0, 0, 0); xp_ch = -1; fpp_st.shaping = 0; }
  ct_let_go(ct_find(SRC_MPE, ch, note), lift);
  if (held) { if (m->nheld > 0) m->nheld--; if (fingers > 0) fingers--; }
  if (!m->nheld) { m->fb = m->fp = m->fs = 0; m->bend = 0; m->press = 0; m->pn = 0; }   /* what the channel said belongs to that finger only */
}
static void surf_expr(int ch, int k, float v)        /* k: 0 glide (semitones), 1 press 0..1, 2 slide -1..1 */
{
  if (MC[ch].nheld > 0) fpp_st.tm[k == 0 ? TM_GLIDE : k == 1 ? TM_PRESS : TM_SLIDE] = v;
  if (mode_now == FPM_SHAPEFX || (fx_layer && sfx_held(ch))) { if (k == 1 && fx_src[FS_SURF]) fp_fx_live = fx_live_of(v); return; }
  if (mode_now == FPM_SHAPE) { if (ch == xp_ch) fp_send_audio(C_GLOBAL, xp_part, k, 0, v, 0); return; }
  for (int s = 0; s < FP_TOUCH; s++) if (CT[s].on && !CT[s].sus && CT[s].src == SRC_MPE && CT[s].ch == ch) fp_send_audio(C_BEND + k, s, 0, 0, v, 0);
}

/* nothing may hang when the way to play changes, a controller says "all notes off" or the pad goes away */
static void surface_reset(void)
{
  for (int c = 0; c < 16; c++) { MC[c].nheld = 0; MC[c].pn = 0; MC[c].fb = MC[c].fp = MC[c].fs = 0; for (int n = 0; n < 128; n++) sfx_note[c][n] = 0; }
  fingers = 0; fx_src[FS_SURF] = 0; fp_fx_live = -1.0f;
  if (xp_ch >= 0) { fp_send_audio(C_GLOBAL, xp_part, 3, 0, 0, 0); xp_ch = -1; }
  fpp_st.shaping = 0;
}
static void release_all(int hard)
{
  fp_send_audio(C_PANIC, hard, 0, 0, 0, 0);
  for (int i = 0; i < FP_TOUCH; i++) CT[i].on = CT[i].sus = 0;
  sustain = 0;
  for (int k = 0; k < FPP_KEYS; k++) key_job[k] = 0;
  for (int t = 0; t < FP_PARTS; t++) hold_part[t].down = 0;
  xp_ch = -1;
  surface_reset();
  fx_src[FS_KEYS] = 0;
  if (hard) fx_latch = 0;
  fx_publish();
}
static void link_lost(void)
{
  for (int i = 0; i < FP_TOUCH; i++) if (CT[i].on && CT[i].src != SRC_KEYS) ct_off(i, 0.5f);
  for (int t = 0; t < FP_PARTS; t++) fp_send_audio(C_GLOBAL, t, 3, 0, 0, 0);
  surface_reset();
  fx_publish();
}

/* ---- MIDI ---------------------------------------------------------------------------------------------------------- */
static int from_pad;                                 /* (fpp_midi_pad: this message came from the linked pad) */
static int is_surface(int ch) { int m = fpp_set.mpe; return from_pad || m == 1 ? 1 : m == 2 ? 0 : ch >= 1; }
/* Everything the linked pad sends is a finger, whatever its channel: a Lightpad left in single-channel mode by another
   app sends every finger on channel 1, and that must still glide, press and slide (its glide, press and slide then
   move every note it holds). FINGERPAINT asks it for MPE anyway (fpm_pad.c). */
void fpp_midi_pad(int status, int d1, int d2) { from_pad = 1; fpp_midi(status, d1, d2); from_pad = 0; }
void fpp_midi(int status, int d1, int d2)
{
  int st = status & 0xF0, ch = status & 15;
  if (st < 0x80 || st == 0xF0) return;
  d1 &= 127; d2 &= 127;
  mchan *m = &MC[ch];
  fpp_st.midi_n = fpp_st.midi_n + 1u;
  if (is_surface(ch)) fpp_st.surf_n = fpp_st.surf_n + 1u;
  if (st == 0x90 || st == 0x80) {
    int down = st == 0x90 && d2 > 0;
    float vel = (float)d2 * (1.0f / 127.0f);
    if (is_surface(ch)) surf_note(ch, d1, down, down ? vel : st == 0x80 ? vel : 0.0f);
    else keyb_note(ch, d1, down, vel);
    fpp_st.fingers = fingers;
    return;
  }
  if (st == 0xB0) {
    /* 123 ALL NOTES OFF (a DAW sends it on every channel when it stops) lets the held notes go and nothing else: the
       painted fields and the latched effects are the player's. 120 ALL SOUND OFF silences those too */
    if (d1 == 120 || d1 == 123) { release_all(d1 == 120); fpp_st.fingers = 0; return; }
    if (d1 == 101) { m->rpn_m = (uint8_t)d2; return; }
    if (d1 == 100) { m->rpn_l = (uint8_t)d2; return; }
    if (d1 == 6 && m->rpn_m == 0 && m->rpn_l == 0) {     /* the pad says how far its glide reaches (on its fingers' channels) */
      if (ch >= 1 && d2 >= 1 && d2 <= 96) bend_learned = (float)d2;
      return;
    }
  }
  if (!is_surface(ch)) {                             /* a keyboard's wheels: for every note the keys play */
    int kp = fpp_keys_part();
    if (st == 0xE0) fp_send_audio(C_GLOBAL, kp, 0, 0, (float)((d1 | (d2 << 7)) - 8192) * (2.0f / 8192.0f), 0);
    else if (st == 0xB0 && d1 == 1) fp_send_audio(C_GLOBAL, kp, 2, 0, (float)d2 * (1.0f / 127.0f), 0);
    else if (st == 0xD0) fp_send_audio(C_GLOBAL, kp, 1, 0, 0.72f + 0.28f * (float)d1 * (1.0f / 127.0f), 0);
    return;
  }
  if (st == 0xE0) { m->bend = (float)((d1 | (d2 << 7)) - 8192) * (1.0f / 8192.0f) * bend_range(); m->fb = 1; surf_expr(ch, 0, m->bend); }
  else if (st == 0xD0) { m->press = (float)d1 * (1.0f / 127.0f); m->fp = 1; m->ph[m->pn & 7] = m->press; m->pt[m->pn & 7] = now; m->pn++; surf_expr(ch, 1, m->press); }
  else if (st == 0xA0) { int s = ct_find(SRC_MPE, ch, d1); if (s >= 0) fp_send_audio(C_PRESS, s, 0, 0, (float)d2 * (1.0f / 127.0f), 0); }
  else if (st == 0xB0 && d1 == 74) {
    m->cc74 = d2; m->fs = 1;
    if (m->nheld > 0 && m->origin < 0) m->origin = d2;
    surf_expr(ch, 2, slide_of(m));
  }
}

/* ================================================================ the pad's grid =================================== */
/* A grid like the pad's own. 5 x 5: from the key's C3 up, five pads a row; IN KEY every pad is the next note of the
   scale (with a five-note scale a row is an octave), ALL NOTES every pad is the next semitone, as the pad comes. 4 x 4,
   2 x 2, 1 x 1: the pad's small grids, every note from C2 (36) – sixteen drum pads, four big ones, one. A kit starts at
   its first drum in the bottom left corner. */
int fpp_grid_n(void) { static const int G[LY_N] = { 5, 5, 4, 2, 1 }; return G[layout()]; }
static int sc_id(void) { int sc = fpp_set.scale; return sc < 0 || sc >= FPP_SCALES ? FPP_SCALES - 1 : sc; }
static int lay_scale(void) { return layout() == LY_KEY ? sc_id() : FPP_SCALES - 1; }   /* the scale the pads are laid out in */
static int big_base(void) { return 48 + 12 * fpp_set.grid_oct + fpp_set.key; }
static int key_base(void) { return fpp_grid_n() < 5 ? 36 : big_base(); }
static float deg_to_pitch(float d)                   /* a place on the grid, in pads from the bottom left one -> a pitch */
{
  int sc = lay_scale(), N = SC_N[sc], D = (int)d;
  if ((float)D > d) D--;
  float fr = d - (float)D;
  int o = D / N, i = D % N; if (i < 0) { i += N; o--; }
  int a = SC_IV[sc][i], b = i + 1 < N ? SC_IV[sc][i + 1] : 12;
  return (float)(key_base() + 12 * o + a) + fr * (float)(b - a);
}
static float pitch_to_deg(float p)
{
  int sc = lay_scale(), N = SC_N[sc];
  float r = p - (float)key_base();
  int o = (int)(r * (1.0f / 12.0f)); if ((float)o * 12.0f > r) o--;
  r -= 12.0f * (float)o;
  int i = N - 1; while (i > 0 && (float)SC_IV[sc][i] > r) i--;
  int a = SC_IV[sc][i], b = i + 1 < N ? SC_IV[sc][i + 1] : 12;
  return (float)(o * N + i) + (r - (float)a) / (float)(b - a);
}
static int mod12(int r)                              /* r within an octave, for r > -240 (through a float: no integer divide) */
{
  int o = (int)((float)(r + 240) * (1.0f / 12.0f) + 0.01f) - 20;
  return r - 12 * o;
}
int fpp_in_scale(int note)
{
  int sc = sc_id(), r = mod12(note - fpp_set.key);
  for (int i = 0; i < SC_N[sc]; i++) if (SC_IV[sc][i] == r) return 1;
  return 0;
}
int fpp_is_root(int note) { return mod12(note - fpp_set.key) == 0; }
int fpp_grid_note(int part, int col, int row)
{
  int g = fpp_grid_n();
  int n = is_drums(part) ? 36 + col + row * g : (int)(deg_to_pitch((float)(col + row * g)) + 0.5f);
  return n < 0 ? 0 : n > 127 ? 127 : n;
}
void fpp_note_pos(int part, int note, float pitch, float *u, float *v)   /* where a sounding note sits on the grid, and where its glide took it */
{
  int g = fpp_grid_n();
  if (is_drums(part)) {
    int rel = note - 36, n = g * g < 16 ? g * g : 16;
    if (rel < 0 || rel >= g * g) rel = (rel % n + n) % n;
    *u = (float)(rel % g) + 0.5f + pitch - (float)note; *v = (float)(rel / g) + 0.5f;
    return;
  }
  float oct = 12.0f * (float)fp_prm.part[part & 3].oct + (float)fp_sound_oct(sound_of(part));
  float dn = pitch_to_deg((float)note - oct), dp = pitch_to_deg(pitch - oct);
  int N = SC_N[lay_scale()], D = (int)(dn + 0.5f); if ((float)D > dn + 0.5f) D--;
  float x = dp - (float)D;
  while (D < 0) D += N;
  while (D >= g * g) D -= N;
  if (D < 0) D = 0;
  *u = (float)(D % g) + 0.5f + x; *v = (float)(D / g) + 0.5f;
}
static int surf_pad(int note)                        /* which of the pad's squares plays this note (0 = the bottom left one) */
{
  float d = pitch_to_deg((float)note);
  int i = (int)(d + (d < 0 ? -0.5f : 0.5f)), g = fpp_grid_n();
  if (i < 0 || i >= g * g) i = ((note - 36) % 16 + 16) % 16;
  return i;
}
/* The picture follows the pad. A note that the grid cannot play changes it at once: the small grids are notes from 36,
   the big one starts at 48, and a note outside the scale says the pad shows every note. The pad also says where the
   finger landed: its slide controller comes just before the note and is the height on the whole pad (127 at the top
   edge). A row and a note together tell the layouts apart: two touches in a row that do not fit the picture and agree
   on another layout, and the picture changes. A grid set by hand (SETUP) stays as it is. */
static int key_index(int note)                       /* the 5 x 5 IN KEY: the pad that plays this note, or -1 */
{
  int sc = sc_id(), N = SC_N[sc], r = note - big_base();
  int o = (int)((float)(r + 240) * (1.0f / 12.0f) + 0.01f) - 20;       /* the octave, rounded down (no integer divide in the audio interrupt) */
  r -= 12 * o;
  for (int i = 0; i < N; i++) if (SC_IV[sc][i] == r) return o * N + i;
  return -1;
}
/* can layout k play this note (1), and did the finger land in that pad's row (3)? cc < 0: where it landed is not known */
static int lay_fit(int k, int note, int cc)
{
  static const int G[LY_N] = { 5, 5, 4, 2, 1 };
  int g = G[k], idx = k == LY_KEY ? key_index(note) : k == LY_ALL ? note - big_base() : note - 36;
  if (idx < 0 || idx >= g * g) return 0;
  if (cc < 0) return 3;
  float r = (float)cc * (1.0f / 127.0f) * (float)g - (float)(idx / g);
  return r > -0.12f && r < 1.12f ? 3 : 1;
}
static void grid_follow(int note, int cc)            /* cc: the slide value the touch began with, or -1 */
{
  static int n_miss, mask, osc, was = -1, flipped; static uint32_t flip_t;
  if (fpp_set.grid != FPG_FOLLOW || follow_off || fpp_set.pad_link) return;
  if (cc == 0 || cc == 64) cc = -1;                  /* (a slide that starts there on every touch says nothing) */
  int cur = lay_now, lay = lay5, to = -1;
  int ord[LY_N] = { cur < LY_4 ? !cur : LY_4, cur < LY_4 ? LY_4 : cur == LY_2 ? LY_4 : LY_2, cur < LY_4 ? LY_2 : cur == LY_1 ? LY_4 : LY_1, cur < LY_4 ? LY_1 : lay, cur < LY_4 ? cur : !lay };
  int fit[LY_N], fc = lay_fit(cur, note, cc);
  for (int k = 0; k < LY_N; k++) fit[k] = lay_fit(k, note, cc);
  if (!fc) {                                         /* not a note of this grid: the best of the others, now */
    for (int i = 0; i < LY_N && to < 0; i++) if (ord[i] != cur && fit[ord[i]] == 3) to = ord[i];
    for (int i = 0; i < LY_N && to < 0; i++) if (ord[i] != cur && fit[ord[i]]) to = ord[i];
    if (to < 0 && note > 51 && cur >= LY_4) to = lay;
    n_miss = 0;
  } else if (cc >= 0) {
    if (fc == 3) n_miss = 0;
    else {
      int m = 0;
      for (int k = 0; k < LY_N; k++) if (k != cur && fit[k] == 3) m |= 1 << k;
      if (n_miss && (mask & m)) mask &= m; else { mask = m; n_miss = 0; }
      if (m) n_miss++;
      if (n_miss >= 2) { for (int i = 0; i < LY_N && to < 0; i++) if (mask & (1 << ord[i])) to = ord[i]; n_miss = 0; }
    }
  }
  if (to < 0 || to == cur) return;
  osc = to == was && flipped && now - flip_t < (uint32_t)(int32_t)(SR * 5.0f) ? osc + 1 : 0;      /* back and forth: a pad laid out some other way */
  was = cur; flip_t = now; flipped = 1;
  if (osc >= 2) { follow_off = 1; lay_now = lay5; fpp_st.layout = layout(); say(SAY_GRID_SET, 0); return; }
  lay_now = to; if (to < LY_4) lay5 = to;
  fpp_st.layout = layout();
  say(SAY_GRID, to);
}

/* ================================================================ the block ========================================= */
static int rec_part, rec_skip;
static void button(int b, int down)
{
  switch (b) {
  case PB_FX:
    if (down) { fxbtn = 1; fx_used = 0; fx_t0 = now; }
    else {
      fxbtn = 0;
      if (!fx_used && now - fx_t0 < (uint32_t)(int32_t)(SR * 0.5f) && fx_latch) { fx_latch = 0; fx_publish(); say(SAY_FX_OFF, 0); }   /* FX alone: the latched effects go */
    }
    fpp_st.fx_shift = fxbtn;
    break;
  case PB_PART1: case PB_PART2: case PB_PART3: case PB_PART4:
    if (!down) break;
    if (fxbtn) { fx_used = 1; mute_toggle(b - PB_PART1); } else select_part(b - PB_PART1);
    break;
  case PB_REC:
    if (down && fxbtn) { fx_used = 1; rec_skip = 1; part_clear(sel); break; }
    if (!down && rec_skip) { rec_skip = 0; break; }
    if (down) rec_part = sel;
    part_button(rec_part, down);
    break;
  case PB_PLAY:
    if (!down) break;
    if (fxbtn) {
      fx_used = 1;
      if (clear_all_arm) { fp_send_audio(C_CLEAR_ALL, 0, 0, 0, 0, 0); say(SAY_ALL_CLEARED, 0); clear_all_arm = 0; }
      else { clear_all_arm = 1; clear_all_t = now; say(SAY_CLEAR_ALL_ASK, 0); }
      break;
    }
    play_stop();
    break;
  case PB_REDO: if (down) part_redo(sel); break;
  default: break;
  }
}

void fpp_init(float sr)
{
  SR = sr > 8000.0f ? sr : 44100.0f;
  fp_fx_live = -1.0f; fp_fx_mask = 0; select_part(0);
  fpp_st.layout = lay_now; fpp_st.bend_st = (int32_t)bend_learned;
  mode_now = fpp_set.mode; grid_prev = fpp_set.grid; mpe_prev = fpp_set.mpe;
}

void fpp_block(int frames)
{
  now += (uint32_t)frames;
  fpp_st.sel = sel; fpp_st.fx_layer = fx_layer;
  int m = fpp_set.mode;
  if (m < 0 || m >= FPM_MODES) m = FPM_DUO;
  if (m != mode_now) { release_all(0); mode_now = m; fpp_st.fingers = 0; }
  if (fpp_set.grid != grid_prev) { grid_prev = fpp_set.grid; follow_off = 0; }   /* set to FOLLOW again: it follows again */
  /* MPE changed (SETUP) while a note is held: its note-off would go the other way (pad <-> keyboard) and miss it, and
     the note would hang. What the pad and a keyboard hold is let go now, as when the link is lost */
  if (fpp_set.mpe != mpe_prev) { mpe_prev = fpp_set.mpe; link_lost(); fpp_st.fingers = 0; }
  fpp_st.layout = layout();
  fpp_st.bend_st = (int32_t)bend_range();
  uint32_t w = pqw;
  for (uint32_t k = pqr; k != w; k++) {
    uint32_t e = pq[k % PQN];
    int ev = (int)(e & 255u), a = (int)((e >> 8) & 255u), b = (int)((e >> 16) & 255u);
    if (ev == PE_KEY) key_event(a, b);
    else if (ev == PE_KPRESS) key_press(a, b);
    else if (ev == PE_BTN) button(a, b);
    else if (ev == PE_SELECT) select_part(a);
    else if (ev == PE_LINK_LOST) { link_lost(); fpp_st.fingers = 0; }
    else if (ev == PE_FX_USED) fx_used = 1;
    else if (ev == PE_SIDE) { select_part((sel + 1) & (FP_PARTS - 1)); say(SAY_SIDE, sel); }
    else if (ev == PE_SIDE_HOLD && a) { if (!fx_layer) { fx_layer = 1; fx_layer_used = 0; } }   /* (notes held ring on) */
    else if (ev == PE_SIDE_HOLD && fx_layer) {
      fx_layer = 0;
      if (mode_now != FPM_SHAPEFX) {                     /* the effects the squares held let go */
        for (int c = 0; c < 16; c++) for (int n = 0; n < 128; n++)
          if (sfx_note[c][n] && sfx_note[c][n] != 255) { fx_hold(FS_SURF, sfx_note[c][n] - 1, 0); sfx_note[c][n] = 0; }
        if (!fx_src[FS_SURF]) fp_fx_live = -1.0f;
      }
      if (b < 300 && !fx_layer_used) { select_part((sel + 1) & (FP_PARTS - 1)); say(SAY_SIDE, sel); }
    }
    else if (ev == PE_SUSTAIN) { sustain_set(a); say(SAY_SUSTAIN, a); }
  }
  pqr = w;
  hold_tick();
}
