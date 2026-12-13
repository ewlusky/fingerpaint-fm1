/* FINGERPAINT for the FM-1 – the pad's own settings: FINGERPAINT sets a ROLI Lightpad up itself, every time it links.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * A Lightpad keeps the settings it was last given (by ROLI Dashboard, NOISE, any app): single-channel or MPE, its
 * sensitivities, its key, scale and grid. FINGERPAINT no longer hopes they are right. It writes them with ROLI's
 * BLOCKS SysEx (a 16-byte "setConfig" a setting), reads back the ones that matter, and keeps the pad's key, scale,
 * octave and grid in step with its own: the pad's own lights then show FINGERPAINT's key and scale. The pad's side
 * button writes the grid setting itself, so a grid that changes under us is the side button: it is counted.
 *
 * The message formats follow ROLI's roli_blocks_basics protocol headers (ISC licence, Copyright (c) 2020 ROLI Ltd):
 *   host -> pad  F0 00 21 10 77 <index> <payload: a bit stream, 7 bits a byte, low bits first> <checksum> F7
 *   pad -> host  F0 00 21 10 77 <0x40 | index> <32-bit time> <messages ...> <type 0> <checksum> F7
 *
 * No hardware here: the app gives it the time and the SysEx that came in, and sends what fpad_next hands out. Every
 * function is called from the app's main loop only (fpad_rx with a message the render put aside). */
#ifndef FPM_PAD_H
#define FPM_PAD_H
#include <stdint.h>

/* the settings FINGERPAINT keeps on the pad (ROLI's config item numbers in FPAD_ID) */
enum { FPAD_MPE, FPAD_CH_LO, FPAD_CH_HI, FPAD_BEND, FPAD_SLIDE_CC, FPAD_SLIDE_MODE, FPAD_FIXED_VEL,
       FPAD_SENS_STRIKE, FPAD_SENS_GLIDE, FPAD_SENS_SLIDE, FPAD_SENS_PRESS, FPAD_SENS_LIFT,
       FPAD_SCALE, FPAD_HIDE, FPAD_KEY, FPAD_OCTAVE, FPAD_GRID, FPAD_N };
extern const uint8_t FPAD_ID[FPAD_N];
#define FPAD_UNKNOWN (-1000)

enum { FPAD_ASK_NOT_YET, FPAD_ASK_YES, FPAD_ASK_API, FPAD_ASK_NO };   /* does the pad answer what we ask? */
typedef struct {
  int32_t linked;                     /* a pad is linked */
  int32_t answers;                    /* FPAD_ASK_* */
  int32_t got[FPAD_N];                /* what the pad said it has (FPAD_UNKNOWN: not said yet) */
  uint32_t side_n;                    /* side button presses seen */
  uint32_t sent_n, heard_n;           /* SysEx sent to the pad, and BLOCKS messages heard from it */
  int32_t set_done;                   /* every wanted setting has been sent at least once since the link */
} fpad_state_t;
extern fpad_state_t fpad;

void fpad_link(int on, uint32_t ms);  /* a pad linked (1) or went away (0): everything is sent again on the next link */
void fpad_want(int item, int32_t v);  /* the value FINGERPAINT wants on the pad; it goes out when it differs */
int  fpad_next(uint32_t ms, uint8_t *out);   /* the next SysEx to send now (its length, at most 24), 0: nothing yet */
void fpad_rx(const uint8_t *m, int n, uint32_t ms);   /* a whole SysEx (F0 .. F7) that came from the pad */
void fpad_feel(int feel);             /* 0 SOFT, 1 MEDIUM, 2 FIRM: the pad's strike, press and lift sensitivities */
int  fpad_scale_id(int fp_scale);     /* FINGERPAINT's scale (FPP_SCALE_NAME order) -> ROLI's scale number */
void fpad_api(void);                  /* ROLI's API mode was asked for (fpm_grid.c): keep it alive with a ping a second */
/* every ACK (0x02, a = packet), button (0x20 down / 0x21 up, a = button) and program event (0x28, a b c) the pad sends */
extern void (*fpad_hook)(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t ms);

/* the bare encoder (the bench checks its bytes against messages captured from real ROLI devices) */
int  fpad_enc_set(int item_id, int32_t v, uint8_t *out);     /* setConfig */
int  fpad_enc_ask(int item_id, uint8_t *out);                /* requestConfig */
int  fpad_enc_cmd(int cmd, uint8_t *out);                    /* device command: 0 begin API, 2 end API, 3 ping */

#endif
