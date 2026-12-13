/* FINGERPAINT – FINGERPAINT GRID on the bench: fpm_grid.c (with fpm_pad.c) loading our program into a pretend
 * Lightpad that keeps a real 7,200-byte memory, ACKs and answers as ROLI's firmware does, and loses packets when asked.
 * Prints "ok NAME" / "FAIL NAME detail", a line each.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky). */
#include <stdio.h>
#include <string.h>
#include "../app/fpm_pad.h"
#include "../app/fpm_grid.h"
#include "../app/fpm_grid_bin.h"

static int fails;
static void ok(int c, const char *name, const char *detail)
{
    printf("%s grid: %s%s%s\n", c ? "ok" : "FAIL", name, c ? "" : "  ", c ? "" : detail);
    if (!c) fails++;
}

/* ---- the pretend pad -------------------------------------------------------------------------------------------- */
static uint8_t mem[7200];
static int api, last_pk, drop_every, n_packets, cfg[128], saved_default, big, api_begun, events_n;
static uint32_t ev_a[64], ev_b[64], ev_c[64];
static uint8_t outq[16][64]; static int outn[16], qn;

typedef struct { const uint8_t *d; int n, i, b; } br;
static unsigned get(br *r, int n)
{
    unsigned v = 0; int s = 0;
    while (n > 0 && r->i < r->n) {
        int take = 7 - r->b; if (take > n) take = n;
        v |= ((unsigned)(r->d[r->i] >> r->b) & ((1u << take) - 1u)) << s;
        s += take; n -= take; r->b += take; if (r->b >= 7) { r->b = 0; r->i++; }
    }
    return v;
}
typedef struct { uint8_t b[64]; int n, bits; } bw;
static void put(bw *w, unsigned v, int n)
{
    while (n > 0) {
        if (!w->bits) w->b[w->n++] = 0;
        int take = 7 - w->bits; if (take > n) take = n;
        w->b[w->n - 1] |= (uint8_t)((v & ((1u << take) - 1u)) << w->bits);
        v >>= take; n -= take; w->bits = (w->bits + take) % 7;
    }
}
static uint8_t cks(const uint8_t *p, int n) { uint8_t c = (uint8_t)n; for (int i = 0; i < n; i++) c = (uint8_t)(c + c * 2 + p[i]); return c & 0x7F; }
static void say(bw *w)                                /* the pad -> host packet, queued for the host's next turn */
{
    put(w, 0, 7);
    uint8_t *o = outq[qn]; int n = 0; const uint8_t H[6] = { 0xF0, 0, 0x21, 0x10, 0x77, 0x41 };
    for (int i = 0; i < 6; i++) o[n++] = H[i];
    for (int i = 0; i < w->n; i++) o[n++] = w->b[i];
    o[n++] = cks(w->b, w->n); o[n++] = 0xF7; outn[qn++] = n;
}
static bw start(void) { bw w; memset(&w, 0, sizeof w); put(&w, 1234, 32); return w; }
static int program_ok(void)
{
    unsigned size = (unsigned)(mem[2] | mem[3] << 8), c = size & 0xffff;
    if (size < 8 || size > 7200) return 0;
    for (unsigned i = 2; i < size; i++) c = (c + c * 2 + mem[i]) & 0xffff;
    return c == (unsigned)(mem[0] | mem[1] << 8);
}
static void pad_hears(const uint8_t *m, int n)
{
    if (n > 200) big = 1;
    if (n < 9 || m[0] != 0xF0 || m[5] & 0x40 || cks(m + 6, n - 8) != m[n - 2]) return;
    br r = { m + 6, n - 8, 0, 0 };
    unsigned t = get(&r, 7);
    if (t == 0x01) {
        unsigned c = get(&r, 9);
        if (c == 0) { api = 1; api_begun++; } else if (c == 2) api = 0; else if (c == 5) saved_default = 1;
        else if (c == 3) { bw w = start(); put(&w, 0x02, 7); put(&w, (unsigned)last_pk, 10); say(&w); }
    } else if (t == 0x10) {
        unsigned c = get(&r, 4);
        if (c == 0) { unsigned id = get(&r, 8); cfg[id & 127] = (int)get(&r, 32); }
        else if (c == 1) { get(&r, 32); unsigned id = get(&r, 8); bw w = start(); put(&w, 0x18, 7); put(&w, 4, 4); put(&w, id, 8); put(&w, (unsigned)cfg[id & 127], 32); put(&w, 0, 32); put(&w, 127, 32); say(&w); }
    } else if (t == 0x03) {
        unsigned a = get(&r, 32), b = get(&r, 32), c = get(&r, 32);
        if (events_n < 64) { ev_a[events_n] = a; ev_b[events_n] = b; ev_c[events_n] = c; events_n++; }
        if (a == 0x50494E47u && api && program_ok()) { bw w = start(); put(&w, 0x28, 7); put(&w, 0x504F4E47u, 32); put(&w, b, 32); put(&w, 3, 32); say(&w); }
    } else if (t == 0x02) {
        if (drop_every && ++n_packets % drop_every == 0) return;   /* lost */
        unsigned p = get(&r, 16); int cur = 0;
        for (;;) {
            unsigned op = get(&r, 3);
            if (op <= 1) break;
            if (op == 2) cur += (int)get(&r, 4); else if (op == 3) cur += (int)get(&r, 8);
            else if (op == 4) { for (;;) { if (cur < 7200) mem[cur] = (uint8_t)get(&r, 8); cur++; if (!get(&r, 1)) break; } }
            else if (op == 5) { int k = (int)get(&r, 4); unsigned v = get(&r, 8); while (k--) { if (cur < 7200) mem[cur] = (uint8_t)v; cur++; } }
            else if (op == 7) { int k = (int)get(&r, 8); unsigned v = get(&r, 8); while (k--) { if (cur < 7200) mem[cur] = (uint8_t)v; cur++; } }
            else return;
        }
        last_pk = (int)p;
        bw w = start(); put(&w, 0x02, 7); put(&w, p, 10); say(&w);
    }
}
static void button(int down) { bw w = start(); put(&w, down ? 0x20 : 0x21, 7); put(&w, 0, 5); put(&w, 0, 12); say(&w); }

/* ---- the host's loop: what the app does (fgrid first, then fpad), the pad answering a turn later ---------------- */
static uint32_t now_ms;
static int sent_n, max_len;
static void run(int ms, int cap)
{
    for (int t = 0; t < ms; t += 5) {
        now_ms += 5;
        for (int i = 0; i < qn; i++) fpad_rx(outq[i], outn[i], now_ms);
        qn = 0;
        uint8_t m[300];
        int n = fgrid_next(now_ms, m, cap);
        if (!n) n = fpad_next(now_ms, m);
        if (n) { sent_n++; if (n > max_len) max_len = n; pad_hears(m, n); }
    }
}
static void fresh(int drop, int cap, const char *what)
{
    memset(mem, 0xAA, sizeof mem); api = 0; last_pk = 37; drop_every = drop; n_packets = 0; saved_default = 0; big = 0;
    api_begun = 0; events_n = 0; qn = 0; sent_n = 0; max_len = 0;
    memset(cfg, 0, sizeof cfg); cfg[2] = 1; cfg[0] = 1; cfg[1] = 1; cfg[20] = 4;
    fpad_hook = fgrid_hook;
    fpad_link(1, now_ms); fgrid_link(1, now_ms);
    for (int t = 0; t < 120000 && fgrid.state != FGRID_ON && fgrid.state != FGRID_FAIL; t += 100) run(100, cap);
    run(300, cap);
    char d[160];
    int prog = !memcmp(mem, FGRID_BIN, FGRID_BIN_N), heap0 = 1;
    for (int i = FGRID_BIN_N; i < 7200; i++) if (mem[i]) heap0 = 0;
    snprintf(d, sizeof d, "state %d fail %d packets %u resends %u prog %d heap0 %d", fgrid.state, fgrid.fail, fgrid.packets, fgrid.resends, prog, heap0);
    char name[96];
    snprintf(name, sizeof name, "%s: the program in the pad's memory byte for byte, the heap cleared", what); ok(prog && heap0, name, d);
    snprintf(name, sizeof name, "%s: it runs (PING -> PONG, version 3)", what); ok(fgrid.state == FGRID_ON && fgrid.version == 3, name, d);
    snprintf(name, sizeof name, "%s: packets no longer than %d bytes", what, cap); ok(max_len <= cap && !big, name, d);
}

int main(void)
{
    fresh(0, 200, "USB");
    ok(api == 1 && api_begun == 1, "the pad in API mode (begun once) and kept there by pings", "");
    ok(!saved_default, "never saved as the pad's default program", "");
    ok(cfg[0] == 2 && cfg[1] == 16 && cfg[2] == 1, "the pad set up first (MPE on channels 2-16)", "");
    int btnm = 0, sens = 0;
    for (int i = 0; i < events_n; i++) { if (ev_a[i] == 0x42544E4Du && ev_b[i] == 0) btnm = 1; if (ev_a[i] == 0x53454E53u && ev_b[i] == 3) sens = 1; }
    ok(btnm && sens, "then the side button is FINGERPAINT's (BTNM 0) and light touches count (SENS 3)", "");

    /* a screen: one heap packet, then its sweep */
    uint32_t w[16];
    for (int i = 0; i < 16; i++) w[i] = FGRID_OWN | FGRID_LOOK(i & 1 ? FGRID_SOLID : FGRID_OUTLINE) | (uint32_t)(0x102030 * (unsigned)(i + 1) & 0xffffff);
    int ev0 = events_n; uint32_t pk0 = fgrid.packets;
    fgrid_screen(w, 16, FGRID_RIGHT);
    run(200, 200);
    int heap_ok = 1;
    for (int i = 0; i < 25; i++) {
        uint32_t want = i < 16 ? w[i] : 0, got = (uint32_t)mem[FGRID_BIN_N + 124 + i * 4] | (uint32_t)mem[FGRID_BIN_N + 125 + i * 4] << 8 | (uint32_t)mem[FGRID_BIN_N + 126 + i * 4] << 16 | (uint32_t)mem[FGRID_BIN_N + 127 + i * 4] << 24;
        if (got != want) heap_ok = 0;
    }
    ok(heap_ok && mem[FGRID_BIN_N + 224] == 1 && fgrid.packets == pk0 + 1, "a screen: 25 pad words and the redraw count in one heap packet", "");
    int scrn = 0; for (int i = ev0; i < events_n; i++) if (ev_a[i] == 0x5343524Eu && ev_b[i] == FGRID_RIGHT) scrn = 1;
    ok(scrn, "then the sweep (SCRN right), after the pad took the colours", "");
    fgrid_screen(w, 4, FGRID_NONE); fgrid_screen(w, 16, FGRID_UP);   /* two at once: the last one wins */
    run(200, 200);
    ok(mem[FGRID_BIN_N + 224] == 2 && mem[FGRID_BIN_N + 124 + 15 * 4] == (uint8_t)w[15], "two screens asked at once: only the last goes out", "");

    /* the side button */
    button(1); run(50, 200);
    ok(fgrid.held == 1 && fgrid.down_n == 1, "side button down: held", "");
    button(0); run(50, 200);
    ok(fgrid.held == 0 && fgrid.up_n == 1, "side button up: let go", "");

    /* unplugged and back: loaded again */
    fpad_link(0, now_ms); fgrid_link(0, now_ms); run(100, 200);
    ok(fgrid.state == FGRID_OFF, "unplugged: nothing more is sent", "");

    fresh(7, 200, "a link that loses every 7th packet");
    fresh(0, 64, "Bluetooth-sized packets");
    fresh(3, 64, "small packets, every 3rd lost");
    pk0 = fgrid.packets; ev0 = events_n;
    fgrid_screen(w, 16, FGRID_LEFT); run(8000, 64);
    heap_ok = mem[FGRID_BIN_N + 224] == 1 && mem[FGRID_BIN_N + 124 + 15 * 4 + 3] == (uint8_t)(w[15] >> 24);
    scrn = 0; for (int i = ev0; i < events_n; i++) if (ev_a[i] == 0x5343524Eu && ev_b[i] == FGRID_LEFT) scrn = 1;
    ok(heap_ok && scrn && fgrid.packets > pk0 + 1, "small packets: a screen in several packets, then its sweep", "");

    /* a pad that never runs it (a different block, old firmware): it gives up and lets go */
    memset(mem, 0, sizeof mem);
    fpad_link(1, now_ms); fgrid_link(1, now_ms);
    drop_every = 1; run(12000, 200);
    ok(fgrid.state == FGRID_FAIL && fgrid.fail == 1 && api == 0, "no ACK at all: gives up after 20 tries and ends API mode", "");

    fgrid_enable(0); fpad_link(1, now_ms); fgrid_link(1, now_ms); drop_every = 0; api_begun = 0; run(3000, 200);
    ok(fgrid.state == FGRID_OFF && api_begun == 0, "turned off: the pad keeps its own program", "");

    /* the encoder against packets captured from a real Lightpad M (pad/host/lpproto.mjs makes the same) */
    uint8_t m[256]; int n = fgrid_enc_fill(1, 0, 7200, 1, m);
    static const char CLEAR[] = "F0 00 21 10 77 00 02 01 00 7C 3F 00 7F 0F 60 7F 03 78 7F 00 7E 1F 40 7F 07 70 7F 01 7C 3F 00 7F 0F 60 7F 03 78 7F 00 7E 1F 40 7F 07 70 7F 01 7C 3F 00 7F 0F 60 7F 03 78 7F 00 7E 1F 40 7F 07 70 7F 01 7C 3F 00 7F 0F 60 7F 03 78 7F 00 7E 1F 40 7F 07 70 7F 01 1C 0F 00 01 0A F7";
    char hx[400]; int k = 0; for (int i = 0; i < n; i++) k += sprintf(hx + k, i ? " %02X" : "%02X", m[i]);
    ok(!strcmp(hx, CLEAR), "the clear packet is byte for byte the one ROLI's protocol makes", hx);
    n = fgrid_enc_event(0x48434F4Cu, 1, 0, m);
    k = 0; for (int i = 0; i < n; i++) k += sprintf(hx + k, i ? " %02X" : "%02X", m[i]);
    ok(!strcmp(hx, "F0 00 21 10 77 00 03 4C 1E 0D 42 14 00 00 00 00 00 00 00 00 00 1F F7"), "a program event as captured from customcolors (index 0)", hx);
    return fails ? 1 : 0;
}
