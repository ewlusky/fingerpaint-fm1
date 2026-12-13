/* FINGERPAINT for the FM-1 – the player: what a finger on the pad, a key and a loop button mean in each way to play.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * It knows no hardware. The app hands it MIDI as it comes in (fpp_midi) and what the panel's keys and loop buttons did
 * (fpp_post), and it tells the sound engine what to play (fp_send_audio).
 *
 * Who writes what: everything here runs in the audio interrupt (fpp_block, then fpp_midi, both before fp_block_begin),
 * but fpp_post, which the app calls (its tick, and its main loop under plat_lock). The main loop writes fpp_set and reads fpp_st; every shared value is 32
 * bits wide and has one writer. The player is the one writer of fp_sel, fp_fx_mask, fp_fx_live and of each part's
 * mute in fp_prm. */
#ifndef FPM_PLAY_H
#define FPM_PLAY_H
#include "fpm_engine.h"

/* ---- the ways to play ------------------------------------------------------------------------------------------- */
enum { FPM_DUO,                       /* the pad and the keys both play */
       FPM_PAINT,                     /* the pad plays; the keys are the loop pedal and the effects */
       FPM_SHAPE,                     /* the keys play; a finger on the pad bends, swells and brightens their notes */
       FPM_SHAPEFX,                   /* the keys play; the pad's squares punch the effects in */
       FPM_FIELD,                     /* the pad and the keys play and paint: what they play goes into the part's field, which plays on */
       FPM_MODES };
extern const char *const FPP_MODE_NAME[FPM_MODES];

/* ---- the pad's grid --------------------------------------------------------------------------------------------- */
enum { LY_KEY, LY_ALL, LY_4, LY_2, LY_1, LY_N };   /* 5 x 5 in key, 5 x 5 every note, 4 x 4, 2 x 2, one big pad */
enum { FPG_FOLLOW, FPG_SET };         /* fpp_set.grid: 0 = as the pad plays, 1 + LY_* = set by hand */
#define FPP_SCALES 10
extern const char *const FPP_SCALE_NAME[FPP_SCALES];
extern const char *const FPP_KEY_NAME[12];
extern const char *const FPP_LAYOUT_NAME[LY_N];

/* ---- what the main loop sets (it alone writes these) --------------------------------------------------------- */
typedef struct {
  volatile int32_t mode;              /* FPM_* */
  volatile int32_t keys_part;         /* the part the keys play: 0 = the selected one, 1..4 */
  volatile int32_t key_press;         /* 1: a key's own pressure counts (the FM-1's keys feel it) */
  volatile int32_t octave;            /* the keys' octave, -2..2 */
  volatile int32_t mpe;               /* 0 AUTO (MIDI channel 1 = a keyboard, 2-16 = the pad), 1 every channel is the pad, 2 none is */
  volatile int32_t bend;              /* what a full pitch bend means: 0 AUTO (48, or what the pad says), 1..5 = 2 12 24 48 96 semitones */
  volatile int32_t slide_abs;         /* slide: 0 from where the finger landed, 1 from the middle of the pad */
  volatile int32_t grid;              /* FPG_FOLLOW, or FPG_SET + LY_* */
  volatile int32_t key, scale, grid_oct;   /* 0..11, 0..FPP_SCALES-1, -2..2 */
  volatile int32_t pad_link;          /* 1: a ROLI pad is linked and FINGERPAINT set it up (fpm_pad.c): every channel it
                                         sends on is a finger, and its grid is the one FINGERPAINT asked for */
  volatile int32_t pad_notes;         /* the 5 x 5 of a melodic part: 0 every note, the scale lit (as NOISE); 1 only the
                                         scale's notes (the pad's hide mode) */
  volatile int32_t slide_rel;         /* 1: the pad measures slide from where the finger landed (64 there) */
} fpp_set_t;
extern fpp_set_t fpp_set;

/* ---- the panel, main loop -> player ----------------------------------------------------------------------------- */
enum { PE_KEY = 1,                    /* a = key 0..26 (0 = F3), b = velocity 1..127, 0 = let go */
       PE_KPRESS,                     /* a = key, b = how hard it is pressed, 0..127 */
       PE_BTN,                        /* a = PB_*, b = 1 pressed, 0 let go */
       PE_SELECT,                     /* a = the part to select, 0..3 */
       PE_LINK_LOST,                  /* the pad or the keyboard went away: let its notes go */
       PE_FX_USED,                    /* FX was held for something the main loop does itself (the dice): letting go is no tap */
       PE_SIDE,                       /* the pad's side button: the next part (as NOISE's next instrument) */
       PE_SUSTAIN,                    /* a = 1: notes ring on after the finger or the key lets go, 0: they all let go now */
       PE_SIDE_HOLD };                /* 1.4, FINGERPAINT GRID on the pad: a = 1 the side button down (the pad's squares are the
                                         effects while it is held), 0 up (b = how long it was held, ms: a quick press with no
                                         effect touched is the next part) */
enum { PB_FX,                         /* held: the keys work as in PAINT (white = effects, black = loops) */
       PB_PART1, PB_PART2, PB_PART3, PB_PART4,   /* select the part (FX held: mute it) */
       PB_REC,                        /* the selected part's loop button: record / play / a new layer; held a second = take a layer off (FX held: clear the part's field, or, when it has none, the part) */
       PB_PLAY,                       /* every loop from its top / stop (FX held, twice: clear them all) */
       PB_REDO,                       /* the layer taken off comes back */
       PB_COUNT };
void fpp_post(int ev, int a, int b);  /* the app's 1 kHz tick, or the main loop with the tick locked out */
#define FPP_KEYS 27

/* ---- for the screen (the player writes) ------------------------------------------------------------------------- */
enum { TM_STRIKE, TM_PRESS, TM_GLIDE, TM_SLIDE, TM_LIFT, TM_COUNT };
enum { SAY_NONE, SAY_MUTED, SAY_UNMUTED, SAY_MEMORY_FULL, SAY_8_LAYERS, SAY_NOTHING_OFF, SAY_TAKE_CANCELLED, SAY_LAYER_OFF,
       SAY_LAYER_BACK, SAY_NOTHING_BACK, SAY_PART_CLEARED, SAY_PART_EMPTY, SAY_CLEAR_ALL_ASK, SAY_ALL_CLEARED,
       SAY_LATCHED, SAY_LATCH_OFF, SAY_FX_OFF, SAY_FULL_CLOSED, SAY_GRID, SAY_GRID_SET, SAY_PLAY, SAY_STOP, SAY_NO_LOOPS,
       SAY_FIELD_CLEARED, SAY_SIDE, SAY_SUSTAIN, SAY_COUNT };
typedef struct {
  volatile int32_t layout;            /* LY_*: the pad's grid as the picture shows it */
  volatile int32_t bend_st;           /* semitones a full bend means now */
  volatile int32_t say, say_arg;      /* SAY_*, and its part or effect */
  volatile uint32_t say_n;            /* counts the messages: a change is a new one */
  volatile uint32_t fx_latch;         /* effects latched (a double tap) */
  volatile int32_t fx_shift;          /* FX is held */
  volatile uint32_t midi_n, surf_n;   /* MIDI messages in, and those of them that came from the pad */
  volatile uint32_t mpe_seen;         /* bit c: a finger played on MIDI channel c + 1 */
  volatile int32_t shaping;           /* SHAPE: a finger is on the pad */
  volatile int32_t fingers;           /* fingers on the pad now */
  volatile float tm[TM_COUNT];        /* the last touch: strike, press, glide (semitones), slide, lift */
  volatile int32_t fx_layer;          /* 1.4: the pad's side button held: its squares are the effects */
  volatile int32_t sel;               /* the selected part */
} fpp_state_t;
extern fpp_state_t fpp_st;
void fpp_say_text(int code, int arg, const char **a, const char **b);   /* a message in two halves, for the screen */

/* ---- the block (audio interrupt) -------------------------------------------------------------------------------- */
void fpp_init(float sr);
void fpp_block(int frames);           /* first: the panel's events, the settings, the held buttons */
void fpp_midi(int status, int d1, int d2);   /* then every MIDI message that came in (status with its channel) */
void fpp_midi_pad(int status, int d1, int d2);   /* the same for a message from the linked pad: every channel a finger */
/* what the pad should show now (the main loop reads it for fpm_pad.c): its grid 1, 2, 4, 5 pads a side, hide mode, and
   the key and octave its lowest note comes from (a kit: 0 and 0, so that the 4 x 4 starts at its first drum, C1) */
void fpp_pad_wants(int32_t *grid, int32_t *hide, int32_t *key, int32_t *oct);

/* ---- the grid, for the picture (they only read) ------------------------------------------------------------------ */
int   fpp_grid_n(void);                                   /* pads a side: 5, 4, 2, 1 */
int   fpp_grid_note(int part, int col, int row);          /* the note a pad plays (row 0 = the bottom one) */
void  fpp_note_pos(int part, int note, float pitch, float *u, float *v);   /* where a sounding note sits, in pads */
int   fpp_in_scale(int note);
int   fpp_is_root(int note);
int   fpp_keys_part(void);                                /* the part the keys play now */
int   fpp_key_job(int key);                               /* what a key does when the keys are the loop pedal: JOB_* */
int   fpp_key_note(int key);                              /* the note a key plays now */
int   fpp_keys_are_jobs(void);
enum { JOB_PART = 0, JOB_MUTE = 4, JOB_UNDO = 8, JOB_REDO, JOB_PLAY, JOB_FX = 16 };

#endif
