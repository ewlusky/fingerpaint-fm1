/* FINGERPAINT for the FM-1 – the sound engine's face: what the panel, the pad link and the screen may ask of it.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * The engine knows no hardware: no calls into the platform, no `double`, no maths library. The app calls it three
 * times a block (begin, the voices – on one core or two –, end) and reads fp_st for the screen.
 *
 * What a part plays by itself: its loop (what the fingers did, layer on layer) and its field (notes that were painted
 * and are played on by dice, db_dice.h). DENSITY and DRIFT are for both: how much of it sounds, and how far it
 * wanders from what was played. At DENSITY 1 and DRIFT 0 a loop is exactly what was played, every time round.
 *
 * Who writes what: the main loop writes fp_prm (but each part's mute) and sends commands with fp_send; the player
 * (fpm_play.c), in the audio interrupt before fp_block_begin, sends with fp_send_audio and writes fp_sel, fp_fx_mask,
 * fp_fx_live and the mutes; the engine writes fp_st. Every shared value is 32 bits wide and has one writer. */
#ifndef FPM_ENGINE_H
#define FPM_ENGINE_H
#include <stdint.h>
#include <stddef.h>

#define FP_PARTS   4
#ifndef FP_VOICES
#define FP_VOICES  8                  /* voices that may sound at once (a build may give more) */
#endif
#define FP_TOUCH   32                 /* touches held at once, from every source (a touch = one finger, one key) */
#define FP_FX      16
#define FP_SOUNDS  30
#define FP_TAKES   8                  /* layers a part: each REC pass is one, UNDO takes the last one off */
#define FP_LAPS    32                 /* loop passes a part's layers were played over, in all */
#define FP_SUB     32                 /* the engine's step inside a block: loop events land on it */
#define FP_BLOCK   256                /* the most frames a block may have (always a multiple of FP_SUB) */
#define FP_FIELD   12                 /* notes a part's field holds: the lightest gives way to a new one */
#define FP_RATES   6                  /* a field's step: 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32 of the bar */
#define FP_STAYS   6                  /* how long paint stays: 1, 2, 4, 8, 16 bars, always */
#define FP_DICE    99                 /* a part's dice: a number 1..99 is always the same phrase */
#ifndef FP_SPLIT
#define FP_SPLIT   3                  /* voices 0..FP_SPLIT-1 are the first core's (it also runs the effects) */
#endif

/* loop memory: one pool for the four parts, handed out in pieces (a part that plays more gets more) */
#define FP_EV_CHUNK  64
#ifndef FP_EV_CHUNKS
#define FP_EV_CHUNKS 150
#endif
#define FP_EVMAX   (FP_EV_CHUNKS * FP_EV_CHUNK)

enum { CAT_DRUMS, CAT_BASS, CAT_KEYS, CAT_LEAD, CAT_PAD, CAT_COUNT };

/* ---- commands ------------------------------------------------------------------------------------------------ */
enum { C_ON = 1, C_OFF, C_BEND, C_PRESS, C_SLIDE,           /* a touch: a = its slot 0..FP_TOUCH-1 */
       C_GLOBAL,                                            /* expression for every keyboard note of part a: b = 0 bend 1 press 2 slide 3 off */
       C_REC, C_UNDO, C_REDO, C_CLEAR, C_PLAY, C_STOP, C_CLEAR_ALL, C_PANIC };
#define ON_AUTO 1                     /* C_ON flag: this source has no pressure of its own (a plain key) */
#define ON_PAINT 2                    /* C_ON flag: the touch paints its note into the part's field */
typedef struct { uint8_t cmd, a, b, c; float v, w; } fp_cmd;
void fp_send(int cmd, int a, int b, int c, float v, float w);         /* the main loop only */
void fp_send_audio(int cmd, int a, int b, int c, float v, float w);   /* the audio interrupt only, before fp_block_begin */

/* ---- what the knobs say (the main loop writes, a block reads once) ------------------------------------------- */
typedef struct {
  int32_t sound, oct, mute;           /* 0..FP_SOUNDS-1, -2..2, 0/1 (mute silences the part's loops) */
  float tone, attack, release, space, press, slide, glide;   /* 0..1, 0.5 = as the sound was made (glide: 1 = all the way) */
  float level, pan;                   /* 0..1, -1..1 */
  float density, drift;               /* what the part plays by itself: how much of it sounds (1 = all), how far it wanders (0 = not) */
  float porta, vib, vdelay, trem;     /* MOTION, 0..1: notes glide into each other, a vibrato and a tremolo come in late (0 = as the sound was made) */
  int32_t rate, stay, dice;           /* its field: the step 0..FP_RATES-1, how long paint stays 0..FP_STAYS-1, the dice 1..FP_DICE */
} fp_part_prm;
typedef struct {
  fp_part_prm part[FP_PARTS];
  float fx_depth, drive, volume, echo, reverb;               /* 0..1 */
  int32_t after;                      /* after a part's first pass: 0 = play, 1 = go on recording a second layer */
  int32_t latency;                    /* frames between a touch and its sound in the ear: layers are laid that much earlier */
  int32_t tempo;                      /* beats a minute until a first loop sets the tempo: 75..148 */
  int32_t feel;                       /* FEEL, how a strike becomes a level: 0 SOFT (a light touch, strike 20 of 127, 7 dB
                                         under the hardest), 1 MEDIUM (11 dB), 2 FIRM (17 dB) */
  int32_t slide_knob;                 /* 1 (the FM-1 with no pad linked): the keys do not slide, so a part's SLIDE knob is
                                         the slide itself, from the middle (left darker, right brighter); 0: how much a
                                         finger's slide does. In the middle the two are the same */
  /* a host that leads (the VIBE in a DAW; the FM-1 leaves these 0): its tempo is the tempo before a loop, a first loop
     begins on the bar REC was pressed in and is whole bars long, and PLAY from the host lands where the song is */
  int32_t host_on;                    /* 1 = a host plays and gives a tempo */
  float host_bpm;                     /* its tempo (> 0 while it gives one, playing or not) */
  int32_t host_pre;                   /* frames since its bar began, at this block's first frame */
  int64_t host_pos;                   /* frames since its song began, at this block's first frame */
} fp_params;
extern fp_params fp_prm;
extern volatile uint32_t fp_fx_mask;  /* bit i = punch-in effect i held */
extern volatile float    fp_fx_live;  /* the depth a finger gives (< 0: fx_depth) */
extern volatile int32_t  fp_sel;      /* the selected part 0..3 */
extern volatile int32_t  fp_voice_limit;   /* voices that may sound at once (the app lowers it when the chip runs hot) */

/* ---- for the screen ------------------------------------------------------------------------------------------- */
enum { PS_EMPTY, PS_REC, PS_PLAY, PS_DUB };
typedef struct {
  volatile int32_t state[FP_PARTS], len[FP_PARTS], pos[FP_PARTS], takes[FP_PARTS], redo[FP_PARTS], target[FP_PARTS],
                   events[FP_PARTS], rec_frames[FP_PARTS];
  volatile int32_t master_len, running, beats, fx_active, voices, ev_free;
  volatile float peak[FP_PARTS], out_peak, bpm;
  volatile uint32_t blocks;
  /* what sounds now, a voice a slot (gen counts the notes a slot has played) */
  volatile int32_t v_part[FP_VOICES], v_gen[FP_VOICES], v_loop[FP_VOICES], v_note[FP_VOICES];
  volatile float v_pitch[FP_VOICES], v_press[FP_VOICES], v_slide[FP_VOICES], v_amp[FP_VOICES];
  /* the fields: a part's painted notes (as they are played, before the part's octave) and how heavy each is, 0..1;
     the step of the phrase it is on and how many steps the phrase has (0: it does not play now) */
  volatile int32_t f_n[FP_PARTS], f_note[FP_PARTS][FP_FIELD], f_step[FP_PARTS], f_steps[FP_PARTS], f_dice[FP_PARTS];
  volatile float f_w[FP_PARTS][FP_FIELD];
  volatile int32_t m_pos;              /* where the first loop's clock is in it (0..master_len-1) */
} fp_state_t;
extern fp_state_t fp_st;

/* ---- keeping the loops (the FM-1, 1.4: SAVE held writes them to the flash, a power-on reads them back) ------------ */
/* Kept: every part's layers (their touches, laps and DENSITY) and the first loop's length; not the fields, not what
   could still be redone. The main loop calls these with the audio locked out (plat_lock), the loops stopped. */
int fp_keep_size(void);                                      /* the bytes the loops take, kept (a header alone: no loop) */
int fp_keep_read(uint32_t off, uint8_t *dst, int n);         /* the kept bytes from off: n of them (fewer at the end) */
int fp_keep_load(const uint8_t *src, int n);                 /* the loops from kept bytes, in place of any (1 = done,
                                                                0 = not loops this version reads: none then) */

/* ---- the block -------------------------------------------------------------------------------------------------- */
void fp_engine_init(float sr);
void fp_block_begin(int frames);                            /* first core: commands and loops become each voice's list */
void fp_block_voices(int first, int last, int bus);         /* any core: voices first..last-1 into bus 0 or 1 */
void fp_block_end(float *out_l, float *out_r);              /* first core: both busses, the effects, the output (-1..1) */

const char *fp_sound_name(int s);
int  fp_sound_cat(int s);
int  fp_sound_is_drums(int s);
int  fp_sound_oct(int s);                                    /* semitones a sound sits under what is played (a bass: -12) */
const char *fp_drum_name(int kit_sound, int note);           /* the drum a note plays in a kit ("KICK") */
#ifdef FP_HOST
/* ---- sounds from a pack (the VIBE only: NOISE packs read from a folder by fp_pack.c) ------------------------------
   Slot k is sound FP_SOUNDS + k. The loader writes fp_pk[k] and its samples (fp_pk_pcm, mono, 16 bits) only while
   fp_pk_gen[k] is 0 and fp_pk_ack[k] says the engine has seen that 0 (it has stopped every voice of the slot); then
   fp_pack_ready(k) makes the sound and gives it a new generation. A voice of an older generation stops at once. */
#define FP_PACKS  4
#define FP_PREG   160                 /* regions (samples on keys and velocities) a sound may have */
#define FP_NSND   (FP_SOUNDS + FP_PACKS)
enum { PL_NONE, PL_ONESHOT, PL_CONT, PL_SUST };
typedef struct {
  int32_t off, len, loop0, loop1;     /* frames in fp_pk_pcm: where it starts, how long; its loop (from off; loop1 > loop0) */
  float rate, root, gain;             /* its sample rate; the note it is in tune at (with tune and transpose); volume factor */
  uint8_t lokey, hikey, lovel, hivel, loop, track, pad0, pad1;   /* track: 0 = every key plays it at its own pitch (a kit) */
} fp_preg;
typedef struct {
  char name[24];
  int32_t cat, drums, n, shift;       /* shift: semitones added to what is played (the grid's middle into the sound's range) */
  float atk, rel;                     /* s */
  float cut, res, pamp, pcut, scut, vcut, pvib, gain;   /* the filter and the five dimensions (fp_sound's meaning) */
  char pad[16][12];                   /* a kit: what each pad is called */
  fp_preg r[FP_PREG];
} fp_pack_info;
extern fp_pack_info fp_pk[FP_PACKS];
extern const int16_t *fp_pk_pcm;
extern volatile uint32_t fp_pk_gen[FP_PACKS], fp_pk_ack[FP_PACKS];
void fp_pack_ready(int k, uint32_t gen);   /* the control flow: fp_pk[k] and its samples are in */
#endif
extern const char *const FP_FX_NAME[FP_FX];
extern const char *const FP_CAT_NAME[CAT_COUNT];
extern const char *const FP_RATE_NAME[FP_RATES];
extern const char *const FP_STAY_NAME[FP_STAYS];

#endif
