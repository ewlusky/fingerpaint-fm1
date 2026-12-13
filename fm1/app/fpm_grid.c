/* FINGERPAINT – FINGERPAINT GRID on the pad (see fpm_grid.h).
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 * The bit packing and message layouts follow ROLI's roli_blocks_basics (ISC, (c) 2020 ROLI Ltd). */
#include "fpm_grid.h"
#include "fpm_pad.h"
#include "fpm_grid_bin.h"

fgrid_state_t fgrid;

#define HEAP_PAD 124                                  /* the program's heap: 25 pad words, then the redraw count */
#define HEAP_GEN 224
#define AREA 7200                                     /* the Lightpad's program + heap */
#define FC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static int enabled = 1;
/* the heap write going out, a packet at a time: from src (or zeros) to the pad's memory at addr */
static const uint8_t *wr_src; static int wr_addr, wr_left, wr_zero, wr_job;   /* wr_job: 1 clear, 2 program, 3 screen */
static uint8_t scr_bytes[101];
static int pk = -1, in_flight = -1, flight_n, tries;  /* the last packet index used; the one waiting for its ACK */
static uint8_t flight[256];
static uint32_t t_sent, t_state;
static int last_ack = -1, hello_n;
static uint8_t gen;
static uint32_t scr[25]; static int scr_dirty, scr_sweep = FGRID_NONE, sweep_after;
typedef struct { uint32_t a, b, c; } ev_t;
static ev_t q[32]; static int qh, qt;

/* ---- the encoder ------------------------------------------------------------------------------------------------ */
typedef struct { uint8_t *b; int n, bits, cap; } gbw;
static void gput(gbw *w, uint32_t v, int n)
{
  while (n > 0) {
    if (!w->bits) { if (w->n >= w->cap) return; w->b[w->n++] = 0; }
    int take = 7 - w->bits; if (take > n) take = n;
    w->b[w->n - 1] |= (uint8_t)((v & ((1u << take) - 1u)) << w->bits);
    v >>= take; n -= take; w->bits += take; if (w->bits >= 7) w->bits = 0;
  }
}
static uint8_t gcks(const uint8_t *p, int n)
{
  uint8_t c = (uint8_t)n;
  for (int i = 0; i < n; i++) c = (uint8_t)(c + c * 2 + p[i]);
  return c & 0x7F;
}
static void gstart(gbw *w, uint8_t *out, int cap)
{
  static const uint8_t H[6] = { 0xF0, 0x00, 0x21, 0x10, 0x77, 0x00 };
  for (int i = 0; i < 6; i++) out[i] = H[i];
  w->b = out + 6; w->n = 0; w->bits = 0; w->cap = cap - 8;
}
static int gend(gbw *w)
{
  w->b[w->n] = gcks(w->b, w->n); w->b[w->n + 1] = 0xF7;
  return w->n + 8;
}
static void gskip(gbw *w, int n)
{
  while (n > 255) { gput(w, 3, 3); gput(w, 255, 8); n -= 255; }
  if (n > 15) { gput(w, 3, 3); gput(w, (uint32_t)n, 8); }
  else if (n > 0) { gput(w, 2, 3); gput(w, (uint32_t)n, 4); }
}
static int gskip_bits(int n) { int b = (n / 255) * 11; n %= 255; return b + (n > 15 ? 11 : n > 0 ? 7 : 0); }
int fgrid_chunk(int offset, int cap)
{
  int n = ((cap - 8) * 7 - 7 - 16 - gskip_bits(offset) - 3 - 3) / 9;
  return n > 120 ? 120 : n < 1 ? 1 : n;
}
int fgrid_enc_heap(int packet, int offset, const uint8_t *data, int n, int last, uint8_t *out)
{
  gbw w; gstart(&w, out, 256);
  gput(&w, 0x02, 7); gput(&w, (uint32_t)packet & 1023u, 16);
  gskip(&w, offset);
  if (n > 0) { gput(&w, 4, 3); for (int i = 0; i < n; i++) { gput(&w, data[i], 8); gput(&w, i < n - 1, 1); } }
  gput(&w, last ? 1u : 0u, 3);
  return gend(&w);
}
static int fill_room(int offset, int cap)              /* zeros that fit a packet at offset */
{
  int bits = (cap - 8) * 7 - 7 - 16 - gskip_bits(offset) - 3;
  return bits < 19 ? 15 : (bits / 19) * 255;
}
int fgrid_enc_fill(int packet, int offset, int count, int last, uint8_t *out)
{
  gbw w; gstart(&w, out, 256);
  gput(&w, 0x02, 7); gput(&w, (uint32_t)packet & 1023u, 16);
  gskip(&w, offset);
  while (count > 255) { gput(&w, 7, 3); gput(&w, 255, 8); gput(&w, 0, 8); count -= 255; }
  if (count > 15) { gput(&w, 7, 3); gput(&w, (uint32_t)count, 8); gput(&w, 0, 8); }
  else if (count > 0) { gput(&w, 5, 3); gput(&w, (uint32_t)count, 4); gput(&w, 0, 8); }
  gput(&w, last ? 1u : 0u, 3);
  return gend(&w);
}
int fgrid_enc_event(uint32_t a, uint32_t b, uint32_t c, uint8_t *out)
{
  gbw w; gstart(&w, out, 32);
  gput(&w, 0x03, 7); gput(&w, a, 32); gput(&w, b, 32); gput(&w, c, 32);
  return gend(&w);
}

/* ---- what goes out ---------------------------------------------------------------------------------------------- */
static void gto(int s, uint32_t ms) { fgrid.state = s; t_state = ms; tries = 0; }
static void gev(uint32_t a, uint32_t b, uint32_t c)
{
  int n = (qh + 1) & 31;
  if (n == qt) return;                                /* (full: a look is dropped, the next screen puts it right) */
  q[qh].a = a; q[qh].b = b; q[qh].c = c; qh = n;
}
void fgrid_enable(int on) { enabled = on; }
void fgrid_link(int on, uint32_t ms)
{
  uint32_t keep_down = fgrid.down_n, keep_up = fgrid.up_n;
  for (unsigned i = 0; i < sizeof fgrid; i++) ((uint8_t *)&fgrid)[i] = 0;
  fgrid.down_n = keep_down; fgrid.up_n = keep_up;
  wr_left = 0; wr_job = 0; pk = -1; in_flight = -1; last_ack = -1; hello_n = 0; qh = qt = 0; gen = 0;
  gto(on && enabled ? FGRID_WAIT : FGRID_OFF, ms);
}
static int send_packet(int n, uint8_t *out, uint32_t ms)   /* a heap packet: kept until its ACK */
{
  for (int i = 0; i < n; i++) flight[i] = out[i];
  flight_n = n; in_flight = pk; t_sent = ms; tries = 1; fgrid.packets++;
  return n;
}
static void write_start(int job, int addr, const uint8_t *src, int n)
{
  wr_job = job; wr_addr = addr; wr_src = src; wr_zero = src == 0; wr_left = n;
}
static int write_next(uint8_t *out, int cap, uint32_t ms)   /* the write's next packet */
{
  pk = (pk + 1) & 1023;
  int n, len;
  if (wr_zero) {
    n = fill_room(wr_addr, cap); if (n > wr_left) n = wr_left;
    len = fgrid_enc_fill(pk, wr_addr, n, n >= wr_left, out);
  } else {
    n = fgrid_chunk(wr_addr, cap); if (n > wr_left) n = wr_left;
    len = fgrid_enc_heap(pk, wr_addr, wr_src, n, n >= wr_left, out);
    wr_src += n;
  }
  wr_addr += n; wr_left -= n;
  return send_packet(len, out, ms);
}
int fgrid_next(uint32_t ms, uint8_t *out, int cap)
{
  if (cap > 256) cap = 256;
  if (fgrid.state == FGRID_OFF || fgrid.state == FGRID_FAIL || cap < 40) return 0;
  if (in_flight >= 0) {                               /* a packet waits for its ACK: again after 250 ms, 20 times */
    if (ms - t_sent < 250u) return 0;
    if (tries >= 20) { fgrid.fail = 1; in_flight = -1; gto(FGRID_FAIL, ms); return fpad_enc_cmd(2, out); }   /* (let go: its own program) */
    tries++; t_sent = ms; fgrid.resends++;
    for (int i = 0; i < flight_n; i++) out[i] = flight[i];
    return flight_n;
  }
  switch (fgrid.state) {
  case FGRID_WAIT:                                    /* the pad set up and answering: begin */
    if (!fpad.set_done || (fpad.answers != FPAD_ASK_YES && fpad.answers != FPAD_ASK_API)) return 0;
    gto(FGRID_API, ms);
    return fpad_enc_cmd(2, out);                      /* endAPIMode, then beginAPIMode (as ROLI's SDK) */
  case FGRID_API:
    if (!tries) { tries = 1; fpad_api(); return fpad_enc_cmd(0, out); }
    if (last_ack < 0 && ms - t_state < 1500u) {       /* the pad's last packet index, from its answer to a ping */
      if (ms - t_sent >= 400u) { t_sent = ms; return fpad_enc_cmd(3, out); }
      return 0;
    }
    pk = last_ack < 0 ? 0 : last_ack;
    gto(FGRID_LOAD, ms);
    write_start(1, 0, 0, AREA);                       /* program + heap cleared, then the program */
    /* fall through */
  case FGRID_LOAD:
    if (!wr_left && wr_job == 1) write_start(2, 0, FGRID_BIN, FGRID_BIN_N);
    else if (!wr_left) { gto(FGRID_HELLO, ms); return 0; }
    return write_next(out, cap, ms);
  case FGRID_HELLO:                                   /* does it run? PING -> PONG */
    if (tries && ms - t_sent < 500u) return 0;
    if (hello_n >= 6) { fgrid.fail = 2; gto(FGRID_FAIL, ms); return fpad_enc_cmd(2, out); }
    tries = 1; t_sent = ms; hello_n++;
    return fgrid_enc_event(FC('P', 'I', 'N', 'G'), (uint32_t)hello_n, 0, out);
  case FGRID_ON:
    if (wr_left) return write_next(out, cap, ms);     /* (a screen in several packets: the redraw count is last) */
    if (wr_job == 3) { wr_job = 0; if (sweep_after != FGRID_NONE) { gev(FC('S', 'C', 'R', 'N'), (uint32_t)sweep_after, 0); sweep_after = FGRID_NONE; } }
    if (scr_dirty) {                                  /* a screen: into the heap (NOISE's way; one packet over USB), then its sweep */
      uint8_t *d = scr_bytes;
      for (int i = 0; i < 25; i++) { uint32_t w = scr[i]; d[i * 4] = (uint8_t)w; d[i * 4 + 1] = (uint8_t)(w >> 8); d[i * 4 + 2] = (uint8_t)(w >> 16); d[i * 4 + 3] = (uint8_t)(w >> 24); }
      d[100] = ++gen; scr_dirty = 0; sweep_after = scr_sweep;
      write_start(3, FGRID_BIN_N + HEAP_PAD, d, 101);
      return write_next(out, cap, ms);
    }
    if (qt != qh) { ev_t e = q[qt]; qt = (qt + 1) & 31; fgrid.events++; return fgrid_enc_event(e.a, e.b, e.c, out); }
    return 0;
  }
  return 0;
}

/* ---- what comes in ---------------------------------------------------------------------------------------------- */
void fgrid_hook(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t ms)
{
  (void)b;
  if (type == 0x02) {                                 /* an ACK (the pad's last packet) */
    last_ack = (int)a;
    if (in_flight >= 0 && (int)a == in_flight) in_flight = -1;
  } else if (type == 0x28) {                          /* the program's event */
    if (a == FC('P', 'O', 'N', 'G') && fgrid.state == FGRID_HELLO) {
      fgrid.version = (int32_t)c;
      gto(FGRID_ON, ms);
      gev(FC('B', 'T', 'N', 'M'), 0, 0);               /* the side button is FINGERPAINT's */
      fgrid_touch(3, 25, 64, 40);
    }
  } else if ((type == 0x20 || type == 0x21) && fgrid.state == FGRID_ON) {   /* the side button */
    int down = type == 0x20;
    if (down && !fgrid.held) { fgrid.held = 1; fgrid.down_n++; fgrid.t_down = ms; }
    else if (!down && fgrid.held) { fgrid.held = 0; fgrid.up_n++; }
  }
}

/* ---- looks ------------------------------------------------------------------------------------------------------ */
void fgrid_screen(const uint32_t *words, int n, int sweep)
{
  for (int i = 0; i < 25; i++) scr[i] = i < n ? words[i] : 0;
  scr_dirty = 1; scr_sweep = sweep;
}
void fgrid_colours(uint32_t root, uint32_t scale, uint32_t out)
{
  gev(FC('C', 'O', 'L', 'R'), 0, root); gev(FC('C', 'O', 'L', 'R'), 1, scale); gev(FC('C', 'O', 'L', 'R'), 2, out);
}
void fgrid_touch(int curve, int floor_pc, int glow, int glow_floor_pc)
{
  gev(FC('S', 'E', 'N', 'S'), (uint32_t)curve, (uint32_t)floor_pc);
  gev(FC('G', 'L', 'O', 'W'), (uint32_t)glow, (uint32_t)glow_floor_pc);
}
