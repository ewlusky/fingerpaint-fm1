/* FINGERPAINT – FINGERPAINT GRID on the pad: our own Lightpad program, loaded into the pad's memory every time it links.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * As ROLI's NOISE app did: the pad in ROLI's API mode, our program put into its RAM (never saved as its default, never
 * its firmware: when the pad is unplugged or let go it runs its own program again), then the pad painted by FINGERPAINT.
 * The program (pad/FingerpaintGrid.littlefoot) plays like ROLI's Note Grid with full MPE, bends light touches up, glows
 * under the lightest tap, sweeps across on a new screen and reports its side button instead of changing its grid.
 *
 * The bytes follow ROLI's roli_blocks_basics (ISC, (c) 2020 ROLI Ltd): sharedDataChange packets of program + heap,
 * acknowledged one at a time (resent after 250 ms), programEvent messages into the program's handleMessage. fpm_pad.c
 * sets the pad up first and keeps pinging it; its fpad_hook hands this module the pad's ACKs, events and button.
 * Main loop only, like fpm_pad.c. */
#ifndef FPM_GRID_H
#define FPM_GRID_H
#include <stdint.h>

enum { FGRID_OFF, FGRID_WAIT, FGRID_API, FGRID_LOAD, FGRID_HELLO, FGRID_ON, FGRID_FAIL };
typedef struct {
  int32_t state;                      /* FGRID_* */
  int32_t version;                    /* the program's version, as it answered PING */
  int32_t held;                       /* the side button is down now */
  uint32_t down_n, up_n;              /* side button presses and releases (FGRID_ON) */
  uint32_t t_down;                    /* when it went down (ms) */
  uint32_t packets, resends, events;  /* sent: heap packets (with the upload), of those resent, program events */
  int32_t fail;                       /* why it gave up: 1 no ACK, 2 no answer to PING */
} fgrid_state_t;
extern fgrid_state_t fgrid;

/* pad words (25 a screen, pad 0 top left, row by row): the pad's own colour and look */
#define FGRID_OWN        0x80000000u                  /* RRGGBB is the pad's own colour (else the grid's colours) */
#define FGRID_LOOK(l)    ((uint32_t)((l) & 7) << 24)  /* 0 gradient, 1 solid, 2 outline, 3 pulsing, 4 blinking, 5 dark */
enum { FGRID_GRADIENT, FGRID_SOLID, FGRID_OUTLINE, FGRID_PULSE, FGRID_BLINK, FGRID_DARK };
enum { FGRID_UP, FGRID_DOWN, FGRID_LEFT, FGRID_RIGHT, FGRID_NONE = -1 };

void fgrid_enable(int on);            /* load it at all (default on) */
void fgrid_link(int on, uint32_t ms); /* the pad linked (1) or went (0): with fpad_link */
/* the next SysEx for the pad (its length, at most cap, 40..256), 0: nothing now. The app sends fpad_next's when this
   has nothing. */
int  fgrid_next(uint32_t ms, uint8_t *out, int cap);
void fgrid_hook(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t ms);   /* fpad_hook: what the pad said */

void fgrid_screen(const uint32_t *words, int n, int sweep);   /* a whole screen: pads 0..n-1 (the rest plain), then a sweep */
void fgrid_colours(uint32_t root, uint32_t scale, uint32_t out);   /* the melodic grid's root, scale and other notes */
void fgrid_touch(int curve, int floor_pc, int glow, int glow_floor_pc);   /* 'SENS' + 'GLOW' (defaults 3, 25, 64, 40) */

/* the encoders (the bench checks them against the PC tool's bytes, pad/host/lpproto.mjs) */
int  fgrid_enc_heap(int packet, int offset, const uint8_t *data, int n, int last, uint8_t *out);
int  fgrid_enc_fill(int packet, int offset, int count, int last, uint8_t *out);   /* count zeros at offset */
int  fgrid_enc_event(uint32_t a, uint32_t b, uint32_t c, uint8_t *out);
int  fgrid_chunk(int offset, int cap);                            /* program bytes that fit a packet at offset */
#endif
