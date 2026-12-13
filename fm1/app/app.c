/* FINGERPAINT for the FM-1 – the app: the panel, the screen and the pad's link, around the player and the sound engine.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky).
 *
 * Part of fm1-base's one compilation unit (device/unity.c, host/plat_host.c), after the platform: its drawing (gfx.c),
 * the screen reader (announce.c), the keys' touch (lib/touch.c) and the Bluetooth device helper (lib/btdev.c) are in
 * scope. The sound engine (fpm_engine.c) and the player (fpm_play.c) are units of their own.
 *
 * Who does what: the audio interrupt reads MIDI and runs the player and the engine (app_render); the 1 kHz tick reads
 * the keys and the loop buttons and posts what they did to the player (app_tick, fpp_post); the main loop reads the
 * rest of the panel, owns the settings, sets the pad up (fpm_pad.c, a unit of its own) and draws. */
#include "fpm_engine.h"
#include "fpm_play.h"
#include "fpm_pad.h"
#include "fpm_grid.h"
#include "spk_voice.h"                 /* the built-in speaker's voice (PIKOVIBE's, measured on an FM-1) */

/* ---------------------------------------------------------------- settings --- */
#define FA_MAGIC 0x46504133u             /* the settings record; another magic loads the defaults */
typedef struct {
    uint8_t sound, tone, attack, release, space, press, slide, glide, level, pan;   /* a sound, then 0..100 each */
    uint8_t density, drift;              /* what the part plays by itself: how much of it (100 = all), how far it wanders (0 = not) */
    uint8_t rate, stay, dice, rsv;       /* its field: the step, how long paint stays, the dice number 1..FP_DICE */
    uint8_t porta, vib, vdelay, trem;    /* MOTION: GLIDE, VIBRATO, DELAY, TREMOLO, 0..100 */
} fa_part_t;
typedef struct {
    uint32_t magic;
    uint8_t mode, keys_part, key_press, after, mpe, bend, slide_abs, grid, key, scale, ble_off, auto_link, usb_host,
            kpage;
    int8_t grid_oct, octave, curve, sens;
    uint8_t fx_depth, drive, echo, reverb;
    fa_part_t part[FP_PARTS];
    char pad_name[21];                   /* the pad last linked by Bluetooth: looked for at power-on */
    uint8_t tempo;                       /* beats a minute while no loop has set the tempo: 75..148 */
    uint8_t feel;                        /* 0 SOFT, 1 MEDIUM, 2 FIRM: the strike's curve, and the pad's sensitivities */
    uint8_t pad_notes;                   /* the 5 x 5: 0 every note, the scale lit; 1 the scale's notes only */
} fa_set_t;
static fa_set_t fa_set;
static uint8_t fa_dirty;                 /* changed since the last save: SAVE is lit */
static uint8_t fa_here;                  /* a pad: linked (Bluetooth, USB) or heard on MIDI IN since the last link went */
static uint8_t fa_mode;                  /* the way to play now: the saved one, or DUO while no pad is here and the saved
                                            one needs the pad (PAINT, SHAPE, SHAPE FX) */
static int fa_mode_for(int m) { return fa_here || m == FPM_DUO || m == FPM_FIELD ? m : FPM_DUO; }
static volatile uint8_t fa_tick_on;      /* the tick reads (app_ui_init: once the keys' readings are set up; not while the
                                            loops are written to the flash) */

enum { FA_PG_MAIN, FA_PG_LINK, FA_PG_SETUP, FA_PG_N, FA_PG_CHECK = FA_PG_N };   /* (PAD CHECK: HOME held) */
enum { FA_KP_PLAY, FA_KP_SOUND, FA_KP_MOTION, FA_KP_MIX, FA_KP_FX, FA_KP_DICE, FA_KP_N };
static const char *const FA_KP_NAME[FA_KP_N] = {"PLAY", "SOUND", "MOTION", "MIX", "FX", "DICE"};
#define FA_TEMPO_LO 75
#define FA_TEMPO_HI 148
#define FA_ROWS 7                        /* rows of a list page */
#define FA_ROW_H 22

static struct {
    char msg[2][24];                     /* a short message over the header */
    uint32_t msg_until;
    uint32_t keys, btn;                  /* held at the last input (the keys: at the last tick, app_tick's) */
    uint8_t prs[NKEYS];                  /* each key's pressure as last sent */
    uint8_t page, row, top;              /* the page; SETUP's row, and the first row shown */
    uint8_t all;                         /* draw everything again */
    uint8_t started, usb_on;
    uint32_t say_n;                      /* the player's message last shown */
    uint32_t knob_t[4];                  /* when each knob was last turned: its value is lit for a moment */
    uint32_t field_keys;                 /* the keys lit for the notes of a field */
    uint32_t hunt_until;                 /* the remembered pad is looked for until then (0: not) */
    uint32_t pad_t, sta_t, calm_t;       /* the picture's and the status lines' last draw; the last look at the load */
    uint32_t surf_n, surf_t;             /* MIDI messages from a pad, and when their count last moved */
    uint32_t side_n;                     /* the pad's side button presses passed on to the player */
    uint32_t home_t, arp_t;              /* when HOME, ARP went down (0: not held) */
    uint8_t home_long, arp_long;         /* held long enough: PAD CHECK opened, SUSTAIN on */
    uint32_t save_t;                     /* when SAVE went down (0: not held) */
    uint8_t save_long;                   /* held long enough: the loops are kept too */
    uint32_t h_head, h_pad, h_knob, h_sta, h_stb, h_tile[FP_PARTS], h_row[FA_ROWS];   /* what each strip shows */
} fa_ui;

static void fa_post(int ev, int a, int b)    /* the main loop's word to the player: the tick (app_tick) posts too, */
{                                            /* and the queue has one writer at a time */
    uint32_t f = plat_lock();
    fpp_post(ev, a, b);
    plat_unlock(f);
}

/* ------------------------------------------------------------------- text --- */
#define FA_TXT 96u                       /* a line of text: the longest is what a screen reader hears of the page */
typedef struct {
    char t[FA_TXT];
    uint32_t n;
} fa_txt;
static void fa_t0(fa_txt *x)
{
    x->n = 0;
    x->t[0] = 0;
}
static void fa_ts(fa_txt *x, const char *s)
{
    while (s && *s && x->n < FA_TXT - 1u)
        x->t[x->n++] = *s++;
    x->t[x->n] = 0;
}
static void fa_ti(fa_txt *x, int32_t v)      /* signed, no padding */
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (v < 0 && x->n < FA_TXT - 1u)
        x->t[x->n++] = '-';
    while (n && x->n < FA_TXT - 1u)
        x->t[x->n++] = t[--n];
    x->t[x->n] = 0;
}
static void fa_tsigned(fa_txt *x, int32_t v)  /* +2, -1, 0 */
{
    if (v > 0)
        fa_ts(x, "+");
    fa_ti(x, v);
}
static int fa_same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}
static uint32_t fa_h(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static uint32_t fa_hs(uint32_t h, const char *s)
{
    while (*s)
        h = fa_h(h, (uint8_t)*s++);
    return fa_h(h, 0xFFu);
}

/* ------------------------------------------------------------------ sound --- */
static float fa_l[APP_BLOCK], fa_r[APP_BLOCK];
static float fa_gain;                    /* glides to MASTER: no step at a block's edge */
static uint8_t fa_two;                   /* the second core runs */
static volatile uint32_t fa_over_n;      /* blocks that took too long */
static volatile uint8_t fa_speaker;      /* nothing in the headphone jack: the built-in speaker plays, and it plays the left
                                            channel only (measured 12-10: PAN R50 silent, PAN C as loud as L50), so the
                                            render goes out as one channel, both sides the same (the USB recording too) */
static float fa_fold;                    /* that fold, glided: 0 stereo .. 0.5 mono */
static spk_voice_t fa_sv;                /* the speaker's voice (spk_voice.h): the jack empty and no computer recording. What
                                            the speaker can't play (under 270 Hz) out, half its 590 Hz bump, +7 dB, and a
                                            limiter that only acts near the top of MASTER */
static float fa_sv_buf[APP_BLOCK];
static uint8_t fa_sv_on;                 /* fa_sv runs (else it starts afresh: its state would be stale) */
static float fa_vmix;                    /* the voice's share, glided 0..1 */

static void fa_job(uint32_t arg)         /* the second core's share: five voices, into a bus of their own */
{
    (void)arg;
    fp_block_voices(FP_SPLIT, FP_VOICES, 1);
}

/* The pad's link, as the main loop sees it (fa_pad): where the pad is, and whether it is a ROLI pad that FINGERPAINT set
 * up (then every channel of it is a finger: fpp_midi_pad). The render reads them. */
static volatile uint32_t fa_pad_to;      /* TO_BLE_DEV (Bluetooth), TO_USB (the port a host), 0: no pad linked */
static volatile int32_t fa_pad_set;
/* What the pad says in SysEx (its settings, its side button) is put together here, a USB-MIDI packet at a time, and
 * handed to the main loop whole (fpm_pad.c runs there): a ring the render writes and the main loop reads */
#define FA_SX_N 4u
#define FA_SX_LEN 96u                    /* (a settings reply is about 30 bytes; anything longer is not one of ours) */
static uint8_t fa_sx[FA_SX_N][FA_SX_LEN], fa_sx_len[FA_SX_N], fa_sx_cur[FA_SX_LEN], fa_sx_bad;
static uint32_t fa_sx_n;
static volatile uint32_t fa_sx_w, fa_sx_r;
static void fa_sx_in(uint32_t pkt, uint32_t cin)
{
    uint32_t k, nb = cin == 4u || cin == 7u ? 3u : cin == 6u ? 2u : 1u;
    for (k = 0; k < nb; k++) {
        uint8_t b = (uint8_t)(pkt >> (8u + 8u * k));
        if (b == 0xF0u) {
            fa_sx_n = 0;
            fa_sx_bad = 0;
        } else if (!fa_sx_n && b != 0xF7u) {
            return;                                  /* (not inside one: a lone system common) */
        }
        if (fa_sx_n < FA_SX_LEN)
            fa_sx_cur[fa_sx_n++] = b;
        else
            fa_sx_bad = 1;
        if (b == 0xF7u) {
            if (!fa_sx_bad && fa_sx_n > 2u && fa_sx_w - fa_sx_r < FA_SX_N) {
                uint32_t i, w = fa_sx_w % FA_SX_N;
                for (i = 0; i < fa_sx_n; i++)
                    fa_sx[w][i] = fa_sx_cur[i];
                fa_sx_len[w] = (uint8_t)fa_sx_n;
                fa_sx_w = fa_sx_w + 1u;
            }
            fa_sx_n = 0;
            return;
        }
    }
}

void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    uint32_t pkt, i;
    int port, on2, spk = fa_speaker, sv;
    float gain = (float)master_q12 * (8300000.0f / 4096.0f), gm;
    if (n > APP_BLOCK)
        n = APP_BLOCK;
    fpp_block((int)n);                               /* the panel's events, the settings, the held buttons */
    while (plat_midi_in(&pkt, &port)) {              /* then the pad: every finger's notes and moves */
        uint32_t st = (pkt >> 8) & 0xFFu, cin = pkt & 15u, to = fa_pad_to;
        int pad = to && (plat_midi_in_from() & to);
        if (cin >= 4u && cin <= 7u) {                /* SysEx: the pad's answers */
            if (pad)
                fa_sx_in(pkt, cin);
        } else if (st >= 0x80u && st < 0xF0u) {
            if (pad && fa_pad_set)
                fpp_midi_pad((int)st, (int)((pkt >> 16) & 0x7Fu), (int)((pkt >> 24) & 0x7Fu));
            else
                fpp_midi((int)st, (int)((pkt >> 16) & 0x7Fu), (int)((pkt >> 24) & 0x7Fu));
        }
    }
    fp_block_begin((int)n);
    on2 = fa_two && plat_cpu2_on() && plat_cpu2_run(fa_job, 0);
    fp_block_voices(0, FP_SPLIT, 0);
    if (!on2 || plat_cpu2_wait() != 0)
        fa_job(0);                                   /* one core: its share here */
    fp_block_end(fa_l, fa_r);
    sv = spk && !plat_usb_audio_rec();               /* a computer records the USB audio before MASTER and the speaker: it
                                                        gets the sound as it is (folded, with the jack empty) */
    if (sv || fa_vmix > 0.0005f) {
        if (!fa_sv_on) {
            spk_voice_init(&fa_sv);
            fa_sv_on = 1;
        }
        gm = gain > fa_gain ? gain : fa_gain;        /* MASTER as it is or where it glides to, the louder: the voice runs
                                                        before it, so it limits only what would clip at the output */
        fa_sv.ceiling = gm * 16.0f > 8300000.0f ? SV_CEIL * (8300000.0f / gm) : SV_CEIL * 16.0f;
        for (i = 0; i < n; i++)
            fa_sv_buf[i] = 0.5f * (fa_l[i] + fa_r[i]);
        spk_voice_block(&fa_sv, fa_sv_buf, (int)n);
    } else {
        fa_sv_on = 0;
        fa_vmix = 0.0f;
    }
    for (i = 0; i < n; i++) {
        float l, r, d;
        fa_gain += (gain - fa_gain) * 0.004f;
        fa_fold += ((spk ? 0.5f : 0.0f) - fa_fold) * 0.004f;
        d = (fa_r[i] - fa_l[i]) * fa_fold;           /* mono: each side (l + r) / 2, so what is panned right and the echo's
                                                        right repeats are heard on the speaker too */
        l = fa_l[i] + d;
        r = fa_r[i] - d;
        if (fa_sv_on) {                              /* the voice in or out over a few ms */
            fa_vmix += ((float)sv - fa_vmix) * 0.004f;
            l += (fa_sv_buf[i] - l) * fa_vmix;
            r += (fa_sv_buf[i] - r) * fa_vmix;
        }
        l *= fa_gain;
        r *= fa_gain;
        lr[2 * i] = (int32_t)(l > 8388000.0f ? 8388000.0f : l < -8388000.0f ? -8388000.0f : l);
        lr[2 * i + 1] = (int32_t)(r > 8388000.0f ? 8388000.0f : r < -8388000.0f ? -8388000.0f : r);
    }
}

void app_overload(void)                  /* audio interrupt: a block took over 90 % of its time */
{
    fa_over_n = fa_over_n + 1u;
    if (fp_voice_limit > 3)
        fp_voice_limit = fp_voice_limit - 1;
}

void app_panic(void) { fp_send(C_PANIC, 1, 0, 0, 0.0f, 0.0f); }

/* --------------------------------------------------------------- settings --- */
static void fa_defaults(void)
{
    static const uint8_t SND[FP_PARTS] = {0, 7, 12, 27};     /* GLASS KEYS, SUB PRESS, SAW HERO, KIT 808: as the VIBE FM edition */
    static const uint8_t PAN[FP_PARTS] = {42, 50, 58, 50};
    uint32_t i;
    memset(&fa_set, 0, sizeof fa_set);
    fa_set.magic = FA_MAGIC;
    fa_set.key_press = 1;
    fa_set.scale = 7;                                        /* PENTA MIN */
    fa_set.auto_link = 1;
    fa_set.fx_depth = 50;
    fa_set.drive = 15;
    fa_set.echo = 50;
    fa_set.reverb = 50;
    fa_set.tempo = 120;
    for (i = 0; i < FP_PARTS; i++) {
        fa_part_t *p = &fa_set.part[i];
        p->sound = SND[i];
        p->tone = p->attack = p->release = p->space = p->press = p->slide = 50;
        p->glide = 100;
        p->level = 80;
        p->pan = PAN[i];
        p->density = 100;                                    /* all of it, and nothing wanders: as it was played */
        p->rate = 1;                                         /* a field: eighths, its paint gone in four bars */
        p->stay = 2;
        p->dice = 1;
        p->vdelay = 30;                                      /* MOTION: no glide, no vibrato or tremolo; when they come, after 0.36 s */
    }
}

static uint8_t fa_lim(uint32_t v, uint32_t max) { return (uint8_t)(v > max ? max : v); }
static int8_t fa_lim8(int32_t v, int32_t lo, int32_t hi) { return (int8_t)(v < lo ? lo : v > hi ? hi : v); }

static void fa_load(void)                /* the saved settings, or the defaults when there are none or they are wrong */
{
    uint32_t i;
    if (plat_store_load(OBJ_SETTINGS, &fa_set, sizeof fa_set) != (int)sizeof fa_set || fa_set.magic != FA_MAGIC) {
        fa_defaults();
        return;
    }
    fa_set.mode = fa_lim(fa_set.mode, FPM_MODES - 1);
    fa_set.keys_part = fa_lim(fa_set.keys_part, FP_PARTS);
    fa_set.key_press = fa_lim(fa_set.key_press, 1);
    fa_set.after = fa_lim(fa_set.after, 1);
    fa_set.mpe = fa_lim(fa_set.mpe, 2);
    fa_set.bend = fa_lim(fa_set.bend, 5);
    fa_set.slide_abs = fa_lim(fa_set.slide_abs, 1);
    fa_set.grid = fa_lim(fa_set.grid, LY_N);
    fa_set.key = fa_lim(fa_set.key, 11);
    fa_set.scale = fa_lim(fa_set.scale, FPP_SCALES - 1);
    fa_set.ble_off = fa_lim(fa_set.ble_off, 1);
    fa_set.auto_link = fa_lim(fa_set.auto_link, 1);
    fa_set.usb_host = fa_lim(fa_set.usb_host, 1);
    fa_set.kpage = fa_lim(fa_set.kpage, FA_KP_N - 1);
    fa_set.grid_oct = fa_lim8(fa_set.grid_oct, -2, 2);
    fa_set.octave = fa_lim8(fa_set.octave, -2, 2);
    fa_set.curve = fa_lim8(fa_set.curve, -5, 5);
    fa_set.sens = fa_lim8(fa_set.sens, -5, 5);
    fa_set.fx_depth = fa_lim(fa_set.fx_depth, 100);
    fa_set.drive = fa_lim(fa_set.drive, 100);
    fa_set.echo = fa_lim(fa_set.echo, 100);
    fa_set.reverb = fa_lim(fa_set.reverb, 100);
    fa_set.tempo = (uint8_t)clamp((int32_t)fa_set.tempo, FA_TEMPO_LO, FA_TEMPO_HI);
    fa_set.feel = fa_lim(fa_set.feel, 2);           /* (settings saved before 1.3 have 0 here: SOFT, every note) */
    fa_set.pad_notes = fa_lim(fa_set.pad_notes, 1);
    for (i = 0; i < FP_PARTS; i++) {
        fa_part_t *p = &fa_set.part[i];
        p->sound = fa_lim(p->sound, FP_SOUNDS - 1);
        p->tone = fa_lim(p->tone, 100);
        p->attack = fa_lim(p->attack, 100);
        p->release = fa_lim(p->release, 100);
        p->space = fa_lim(p->space, 100);
        p->press = fa_lim(p->press, 100);
        p->slide = fa_lim(p->slide, 100);
        p->glide = fa_lim(p->glide, 100);
        p->level = fa_lim(p->level, 100);
        p->pan = fa_lim(p->pan, 100);
        p->density = fa_lim(p->density, 100);
        p->drift = fa_lim(p->drift, 100);
        p->rate = fa_lim(p->rate, FP_RATES - 1);
        p->stay = fa_lim(p->stay, FP_STAYS - 1);
        p->dice = (uint8_t)clamp((int32_t)p->dice, 1, FP_DICE);
        p->porta = fa_lim(p->porta, 100);
        p->vib = fa_lim(p->vib, 100);
        p->vdelay = fa_lim(p->vdelay, 100);
        p->trem = fa_lim(p->trem, 100);
    }
    fa_set.pad_name[20] = 0;
}

/* the settings to the player and the engine (the player alone writes a part's mute and the selected part) */
static void fa_apply(void)
{
    uint32_t i;
    fa_mode = (uint8_t)fa_mode_for(fa_set.mode);
    fpp_set.mode = fa_mode;
    fp_prm.slide_knob = !fa_here;                    /* (no pad: the keys do not slide, SLIDE is the slide) */
    fpp_set.keys_part = fa_set.keys_part;
    fpp_set.key_press = fa_set.key_press;
    fpp_set.octave = fa_set.octave;
    fpp_set.mpe = fa_set.mpe;
    fpp_set.bend = fa_set.bend;
    fpp_set.slide_abs = fa_set.slide_abs;
    fpp_set.grid = fa_set.grid;
    fpp_set.key = fa_set.key;
    fpp_set.scale = fa_set.scale;
    fpp_set.grid_oct = fa_set.grid_oct;
    fpp_set.pad_notes = fa_set.pad_notes;
    fp_prm.feel = fa_set.feel;
    for (i = 0; i < FP_PARTS; i++) {
        const fa_part_t *s = &fa_set.part[i];
        fp_part_prm *p = &fp_prm.part[i];
        p->sound = s->sound;
        p->oct = 0;
        p->tone = (float)s->tone * 0.01f;
        p->attack = (float)s->attack * 0.01f;
        p->release = (float)s->release * 0.01f;
        p->space = (float)s->space * 0.01f;
        p->press = (float)s->press * 0.01f;
        p->slide = (float)s->slide * 0.01f;
        p->glide = (float)s->glide * 0.01f;
        p->level = (float)s->level * 0.01f;
        p->pan = ((float)s->pan - 50.0f) * 0.02f;
        p->density = (float)s->density * 0.01f;
        p->drift = (float)s->drift * 0.01f;
        p->rate = s->rate;
        p->stay = s->stay;
        p->dice = s->dice;
        p->porta = (float)s->porta * 0.01f;
        p->vib = (float)s->vib * 0.01f;
        p->vdelay = (float)s->vdelay * 0.01f;
        p->trem = (float)s->trem * 0.01f;
    }
    fp_prm.fx_depth = (float)fa_set.fx_depth * 0.01f;
    fp_prm.drive = (float)fa_set.drive * 0.01f;
    fp_prm.echo = (float)fa_set.echo * 0.01f;
    fp_prm.reverb = (float)fa_set.reverb * 0.01f;
    fp_prm.volume = 0.8f;                            /* (MASTER is the volume) */
    fp_prm.after = fa_set.after;
    fp_prm.tempo = fa_set.tempo;
    fp_prm.latency = 2 * (int32_t)APP_BLOCK;         /* a touch is heard about two blocks later: layers are laid that much earlier */
}

static int fa_store(void)                /* 0 = saved (a save stops the sound for a moment: only when asked) */
{
    int rc = plat_store_save(OBJ_SETTINGS, &fa_set, sizeof fa_set);
    if (rc == 0)
        fa_dirty = 0;
    return rc;
}

int fa_ble_off(void) { return fa_set.ble_off; }

/* ------------------------------------------------------------ the loops kept --- */
/* SAVE held: the settings, and every part's loops (fpm_engine.h fp_keep_*: their layers, laps, touches, DENSITY). The
 * loops go to the flash's data area as two copies, A and B, and the newer whole one counts: its header (the size, a
 * CRC-32 of the bytes, a number one higher each time) is written last, after the bytes were read back and checked, so
 * a power cut while one is written leaves the one before. Their own place: above FMLOOP's song (0x97000..0xB2FFF, so
 * a unit that has had both keeps both) and below the store's objects (OBJ_PANEL at 0xDC000). The loops stop while
 * they are written (an erase silences the sound for 8-17 ms) and play on after. At power-on they come back, stopped:
 * PLAY plays them. SAVE held with nothing recorded keeps nothing: the loops kept before are forgotten */
#define FA_KEEP_A 0xB3000u
#define FA_KEEP_B 0xC7000u
#define FA_KEEP_N 0x14000u                       /* a copy: 20 sectors, 80 KiB (the loops' memory is 77 KB at most) */
#define FA_KEEP_HEAD 32u                         /* the header's room before the bytes */
#define FA_KEEP_MAGIC 0x4B4C5046u                /* "FPLK" */
#define FA_KEEP_HOLD 600u                        /* ms SAVE is held for the loops */
typedef struct {
    uint32_t magic, seq, len, crc, hcrc;         /* hcrc: of the four before it */
} fa_keep_t;
static struct {
    uint8_t step, was;                           /* 1: the loops asked to stop, kept when they have; they played */
    uint8_t back;                                /* the loops came back at power-on: said once the screen is up */
    uint32_t t, last;                            /* when it was asked; the last result (0 kept, else the error) */
} fa_kp;

static uint32_t fa_crc(uint32_t c, const uint8_t *p, uint32_t n)   /* zlib's CRC-32 (chains: fa_crc(fa_crc(0, a), b)) */
{
    uint32_t k;
    c = ~c;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8u; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static const fa_keep_t *fa_keep_whole(uint32_t base)     /* the copy at base: its header when it is whole, else 0 */
{
    const fa_keep_t *h = (const fa_keep_t *)(const void *)plat_data(base);
    const uint8_t *d = plat_data(base + FA_KEEP_HEAD);
    if (!h || !d || h->magic != FA_KEEP_MAGIC || h->len > FA_KEEP_N - FA_KEEP_HEAD ||
        h->hcrc != fa_crc(0, (const uint8_t *)h, 16u) || fa_crc(0, d, h->len) != h->crc)
        return 0;
    return h;
}

static uint32_t fa_keep_now(const fa_keep_t **hp)        /* the newer whole copy: where it is (0: none) */
{
    const fa_keep_t *a = fa_keep_whole(FA_KEEP_A), *b = fa_keep_whole(FA_KEEP_B);
    if (a && (!b || (int32_t)(a->seq - b->seq) > 0)) {
        *hp = a;
        return FA_KEEP_A;
    }
    *hp = b;
    return b ? FA_KEEP_B : 0u;
}

static int fa_keep_write(void)           /* the loops into the older copy: 0 = kept, 1 = they changed meanwhile, 2 = the
                                          * flash refused, 3 = too big (main loop, the loops stopped) */
{
    static uint8_t buf[256];             /* (a page of the flash at a time) */
    const fa_keep_t *h;
    fa_keep_t nh;
    uint32_t cur = fa_keep_now(&h), at = cur == FA_KEEP_A ? FA_KEEP_B : FA_KEEP_A, end = at, off, crc = 0, lk;
    uint32_t seq = cur ? h->seq + 1u : 1u;
    int size, n;
    lk = plat_lock();
    size = fp_keep_size();
    plat_unlock(lk);
    if (size <= 0 || (uint32_t)size > FA_KEEP_N - FA_KEEP_HEAD)
        return 3;
    for (off = 0; off < (uint32_t)size; off += (uint32_t)n) {
        lk = plat_lock();                /* (the audio interrupt owns the loops: a page of them at a time, it waits) */
        n = fp_keep_read(off, buf, (int)sizeof buf);
        plat_unlock(lk);
        if (n <= 0 || off + (uint32_t)n > (uint32_t)size)
            return 1;
        while (end < at + FA_KEEP_HEAD + off + (uint32_t)n) {    /* the sectors erased as the bytes reach them */
            if (plat_data_erase(end))
                return 2;
            end += 0x1000u;
        }
        if (plat_data_write(at + FA_KEEP_HEAD + off, buf, (uint32_t)n))
            return 2;
        crc = fa_crc(crc, buf, (uint32_t)n);
    }
    lk = plat_lock();
    n = fp_keep_size();
    plat_unlock(lk);
    if (n != size)
        return 1;
    if (!plat_data(at + FA_KEEP_HEAD) || fa_crc(0, plat_data(at + FA_KEEP_HEAD), (uint32_t)size) != crc)
        return 2;                        /* (read back: what the flash holds) */
    nh.magic = FA_KEEP_MAGIC;
    nh.seq = seq;
    nh.len = (uint32_t)size;
    nh.crc = crc;
    nh.hcrc = fa_crc(0, (const uint8_t *)&nh, 16u);
    if (plat_data_write(at, &nh, sizeof nh) || !fa_keep_whole(at))
        return 2;
    return 0;
}

static void fa_keep_ask(uint32_t now)    /* SAVE held: the loops stop, and are kept at the next frame that finds them stopped */
{
    if (fa_kp.step)
        return;
    fa_kp.step = 1;
    fa_kp.t = now;
    fa_kp.was = fp_st.running && fp_st.master_len > 0;
    fp_send(C_STOP, 0, 0, 0, 0.0f, 0.0f);   /* (what is being recorded closes: kept too) */
    app_say("KEEPING", "THE LOOPS");
}

static void fa_keep_tick(uint32_t now)
{
    int rc, st;
    if (!fa_kp.step || (fp_st.running && now - fa_kp.t < 500u))
        return;
    fa_kp.step = 0;
    if (fp_st.running) {                 /* (PLAY again before they stopped: not now) */
        app_say("LOOPS NOT KEPT", "THEY PLAY");
        return;
    }
    fa_tick_on = 0;                      /* (nothing starts a layer while they are written: the keys wait) */
    st = fa_store();
    rc = fa_keep_write();
    fa_tick_on = 1;
    fa_kp.last = (uint32_t)rc;
    if (fa_kp.was)
        fp_send(C_PLAY, 0, 0, 0, 0.0f, 0.0f);
    if (rc == 0 && st == 0)
        app_say(fp_st.master_len > 0 ? "LOOPS KEPT" : "NO LOOPS KEPT", fp_st.master_len > 0 ? "+ SETTINGS" : "SETTINGS SAVED");
    else
        app_say("KEEP FAILED", rc == 3 ? "TOO BIG" : rc == 1 ? "TRY AGAIN" : "FLASH");
}

static void fa_keep_load(void)           /* power-on: the newer whole copy's loops, stopped */
{
    const fa_keep_t *h;
    uint32_t at = fa_keep_now(&h), lk;
    int ok;
    if (!at)
        return;
    lk = plat_lock();
    ok = fp_keep_load(plat_data(at + FA_KEEP_HEAD), (int)h->len);
    plat_unlock(lk);
    fa_kp.back = (uint8_t)(ok && fp_keep_size() > 16);
}

void app_init(void)
{
    fp_engine_init(44100.0f);
    fa_load();
    fa_apply();
    fpp_init(44100.0f);
    fa_keep_load();                                  /* the loops kept with SAVE held, stopped */
    if (plat_cpu2_set(1) == 0)
        fa_two = 1;                                  /* else one core does it all */
}

/* --------------------------------------------------------------- messages --- */
void app_say(const char *a, const char *b)
{
    uint32_t i;
    for (i = 0; i < 23u && a && a[i]; i++)
        fa_ui.msg[0][i] = a[i];
    fa_ui.msg[0][i] = 0;
    for (i = 0; i < 23u && b && b[i]; i++)
        fa_ui.msg[1][i] = b[i];
    fa_ui.msg[1][i] = 0;
    fa_ui.msg_until = plat_ms() + 1400u;
    if (ann_on()) {                                  /* and to a screen reader */
        fa_txt t;
        fa_t0(&t);
        fa_ts(&t, fa_ui.msg[0]);
        if (fa_ui.msg[1][0]) {
            fa_ts(&t, " ");
            fa_ts(&t, fa_ui.msg[1]);
        }
        ann_say(t.t, 0, ANN_NOW);
    }
}

static void fa_player_says(void)         /* what the player has to say: a loop closed, a layer taken off... */
{
    uint32_t n = fpp_st.say_n;
    const char *a, *b;
    if (n == fa_ui.say_n)
        return;
    fa_ui.say_n = n;
    fpp_say_text(fpp_st.say, fpp_st.say_arg, &a, &b);
    app_say(a, b);
}

static void fa_part_text(fa_txt *t, int part)        /* "PART 2" */
{
    fa_ts(t, "PART ");
    fa_ti(t, part + 1);
}

/* a screen reader that has just started listening (or asks) hears where things stand */
static void fa_speak(uint32_t now)
{
    if (ann_on() && ann_where()) {
        fa_txt t;
        int sel = fp_sel & 3;
        fa_t0(&t);
        fa_ts(&t, APP_NAME ". ");
        fa_ts(&t, fa_ui.page == FA_PG_LINK ? "PAD LINK. " : fa_ui.page == FA_PG_SETUP ? "SETUP. " : fa_ui.page == FA_PG_CHECK ? "PAD CHECK. " : "");
        fa_ts(&t, "WAY TO PLAY ");
        fa_ts(&t, FPP_MODE_NAME[fa_mode]);
        fa_ts(&t, ". ");
        fa_part_text(&t, sel);
        fa_ts(&t, " ");
        fa_ts(&t, fp_sound_name(fa_set.part[sel].sound));
        if (fp_voice_limit < FP_VOICES) {            /* (what the bottom line shows: voices shed, and on SETUP the load) */
            fa_ts(&t, ". MAX ");
            fa_ti(&t, fp_voice_limit);
        }
        if (fa_ui.page == FA_PG_SETUP) {
            fa_ts(&t, ". CPU ");
            fa_ti(&t, (int32_t)plat_cpu_pct());
        }
        ann_say(t.t, 0, ANN_NOW);
    }
    ann_tick(now);
}

/* ------------------------------------------------------------ the pad link --- */
static void fa_usb_host(int on)          /* the USB port: a computer's (0) or a pad's, behind a powered hub (1) */
{
    plat_usb_host(on);
    fa_ui.usb_on = (uint8_t)(on != 0);
}

static void fa_hunt(uint32_t now)        /* look for the pad linked last, for a minute */
{
    fa_ui.hunt_until = 0;
    if (FM1B_BLE_CENTRAL && fa_set.auto_link && !fa_set.ble_off && fa_set.pad_name[0])
        fa_ui.hunt_until = (now + 60000u) | 1u;
}

static void fa_link_save(void)           /* SAVE on the link page: link the pad picked, or let the linked one go */
{
    int ev;
    if (!FM1B_BLE_CENTRAL || fa_set.ble_off) {
        app_say("BLUETOOTH", "IS OFF");
        return;
    }
    ev = btdev_save();
    if (ev == BTDEV_LET_GO) {
        fa_ui.hunt_until = 0;
        fa_post(PE_LINK_LOST, 0, 0);    /* (a finger still down on the pad let go of: its note-off will not come) */
    }
    if (ev == BTDEV_CONNECTING)
        app_say("LINKING", btdev_name());
    else
        app_say("PAD", btdev_word(ev));
}

static void fa_link(uint32_t now)
{
    int ev, m;
    uint32_t n = fpp_st.surf_n;
    if (n != fa_ui.surf_n) {             /* a pad plays (by any way in) */
        fa_ui.surf_n = n;
        fa_ui.surf_t = now | 1u;
    }
    if (FM1B_BLE_CENTRAL) {
        int hunting = fa_ui.hunt_until != 0u;
        if (hunting && ((int32_t)(now - fa_ui.hunt_until) >= 0 || btdev_ready() || fa_set.ble_off || !fa_set.auto_link)) {
            hunting = 0;
            fa_ui.hunt_until = 0;
        }
        btdev_page((fa_ui.page == FA_PG_LINK || hunting) && !fa_set.ble_off);
        if (hunting && !btdev_busy()) {  /* the remembered pad is there: link it */
            int i, cnt = btdev_count();
            char name[21];
            for (i = 0; i < cnt; i++)
                if (btdev_found(i, name, 0) && fa_same(name, fa_set.pad_name)) {
                    btdev_choose(i);
                    if (btdev_save() == BTDEV_CONNECTING)
                        app_say("LINKING", name);
                    break;
                }
        }
        while ((ev = btdev_event()) != BTDEV_NONE) {
            if (ev == BTDEV_CONNECTED) {
                const char *nm = btdev_name();
                fa_ui.hunt_until = 0;
                app_say("PAD", "LINKED");
                if (nm[0] && !fa_same(nm, fa_set.pad_name)) {    /* remembered: looked for at the next power-on */
                    uint32_t i;
                    for (i = 0; i < 20u && nm[i]; i++)
                        fa_set.pad_name[i] = nm[i];
                    fa_set.pad_name[i] = 0;
                    fa_store();
                }
            } else if (ev == BTDEV_NO_ANSWER) {
                if (!hunting)
                    app_say("PAD", "NO ANSWER");
            } else if (ev == BTDEV_LOST) {
                app_say("PAD", "LOST");
                fa_post(PE_LINK_LOST, 0, 0);
                fa_ui.surf_t = 0;
                fa_hunt(now);
            } else if (ev == BTDEV_COMPUTER_GONE) {  /* a computer or a tablet that played over Bluetooth went away
                                                       * mid-note: what its notes hold is let go (as for the pad) */
                fa_post(PE_LINK_LOST, 0, 0);
            }
        }
    }
    m = plat_usb_host_msg();
    if (m == USBH_MSG_MIDI) {
        const char *nm = plat_usb_host_name();
        app_say("USB PAD", nm && nm[0] ? nm : "LINKED");
    } else if (m == USBH_MSG_NOMIDI) {
        app_say("USB", "NOT A MIDI DEVICE");
    } else if (m == USBH_MSG_LOW) {
        app_say("USB", "LOW SPEED DEVICE");
    } else if (m == USBH_MSG_LOST) {
        app_say("USB PAD", "LOST");
    }
    if (plat_usb_lost()) {               /* a USB session ended: what its notes hold is let go */
        fa_post(PE_LINK_LOST, 0, 0);
        fa_ui.surf_t = 0;
    }
}

/* The pad set up, every time it links (fpm_pad.c): FINGERPAINT's settings out as ROLI's SysEx, its answers in, the
 * player told when the pad is set up (every channel a finger, the grid the part's own) and when its side button went */
static void fa_sysex_send(const uint8_t *m, int n, uint32_t to)     /* F0 .. F7 as USB-MIDI packets */
{
    int i = 0;
    while (i < n) {
        int left = n - i, k = left > 3 ? 3 : left;
        uint32_t cin = left > 3 ? 4u : left == 3 ? 7u : left == 2 ? 6u : 5u;
        uint32_t pkt = cin | (uint32_t)m[i] << 8 | (k > 1 ? (uint32_t)m[i + 1] << 16 : 0u) | (k > 2 ? (uint32_t)m[i + 2] << 24 : 0u);
        plat_midi_send(pkt, to);
        i += k;
    }
}

/* 1.4: FINGERPAINT GRID, our own program, in the pad's memory (fpm_grid.c), the way NOISE drove the pad: each part its
 * own screen (a kit's pads each a colour, a melodic part in its colour with the root lit), a sweep across when the part
 * changes, and the side button the player's (PE_SIDE_HOLD): held, the pad is the sixteen effects. As the VIBE edition. */
static const uint32_t FA_PCOL[FP_PARTS] = { 0xFF4FA3, 0x35D0FF, 0xFFD23F, 0x5BE37A };
static const uint32_t FA_FXCOL[4] = { 0x35D0FF, 0xFF9838, 0xFF4FA3, 0xA98BFF };   /* the effects, four to a colour */
static uint32_t fa_grid_key = 0xFFFFFFFFu, fa_grid_h, fa_grid_down, fa_grid_up, fa_grid_n;   /* (n: screens sent) */
static int fa_grid_feel = -1;
static uint32_t fa_mix(uint32_t a, uint32_t b, int t256)
{
    uint32_t o = 0;
    int s;
    for (s = 0; s < 24; s += 8)
        o |= ((((a >> s) & 255u) * (uint32_t)(256 - t256) + ((b >> s) & 255u) * (uint32_t)t256) >> 8) << s;
    return o;
}
static int fa_grid_pad(int sq, int g) { return (g - 1 - sq / g) * g + sq % g; }   /* a square (bottom left 0) -> the pad's own number */
static void fa_grid(uint32_t now)
{
    static const uint32_t KIT[4] = { 0, 0x4FA6F3, 0xFB8A4D, 0xCC55DE };
    static const int8_t CURVE[3] = { 3, 1, 0 }, FLOOR[3] = { 25, 10, 0 }, GLOWF[3] = { 40, 25, 15 };
    uint32_t w[25], key, pc, h;
    int i, n, g, sel, fx, drums, sweep, was_fx, was_sel, f;
    if (fgrid.state != FGRID_ON) {
        fa_grid_key = 0xFFFFFFFFu;
        fa_grid_feel = -1;
        return;
    }
    if (fgrid.down_n != fa_grid_down) {                  /* the side button: down, and up with how long it was held */
        fa_grid_down = fgrid.down_n;
        fa_post(PE_SIDE_HOLD, 1, 0);
    }
    if (fgrid.up_n != fa_grid_up) {
        fa_grid_up = fgrid.up_n;
        fa_post(PE_SIDE_HOLD, 0, (int)(now - fgrid.t_down));
    }
    f = fa_set.feel > 2u ? 2 : (int)fa_set.feel;         /* PAD FEEL: SOFT bends light touches up most, glows under the lightest */
    if (f != fa_grid_feel) {
        fa_grid_feel = f;
        fgrid_touch(CURVE[f], FLOOR[f], 64, GLOWF[f]);
    }
    sel = (int)fpp_st.sel & (FP_PARTS - 1);
    fx = fpp_st.fx_layer != 0;
    drums = fp_sound_is_drums(fp_prm.part[sel].sound);
    g = fpp_grid_n();
    key = (uint32_t)fx << 20 | (uint32_t)sel << 16 | (uint32_t)(fp_prm.part[sel].sound & 0xFFF) << 4 | (uint32_t)g;
    /* the screen, worked out every pass and sent when it differs: a KEY, a SCALE or a layout that moves the notes
       changes the colours without changing the part, the sound or the grid's size (the key above then says which way
       to sweep: none, the colours change where they are) */
    pc = FA_PCOL[sel];
    for (i = 0; i < 25; i++)
        w[i] = 0;
    if (fx) {
        n = 16;
        for (i = 0; i < 16; i++)
            w[fa_grid_pad(i, 4)] = FGRID_OWN | FGRID_LOOK(FGRID_SOLID) | FA_FXCOL[i >> 2];
    } else if (drums) {
        n = g * g;
        for (i = 0; i < n; i++) {
            uint32_t c = i % g == 0 ? pc : KIT[(i % g) & 3];
            if (i / g == g - 1 && g > 1)
                c = fa_mix(c, 0xFFFFFFu, 90);
            w[fa_grid_pad(i, g)] = FGRID_OWN | c;
        }
    } else {                             /* melodic, as NOISE: a two-colour gradient by the note's place in the octave, the
                                            root white, the notes outside the scale a dim slate */
        uint32_t c2 = FA_PCOL[(sel + 1) & (FP_PARTS - 1)];
        n = g * g;
        for (i = 0; i < n; i++) {
            int nt = fpp_grid_note(sel, i % g, i / g), pcl = ((nt - (int)fa_set.key) % 12 + 12) % 12;
            w[fa_grid_pad(i, g)] = FGRID_OWN | (fpp_is_root(nt) ? 0xFFFFFFu : fpp_in_scale(nt) ? fa_mix(pc, c2, pcl * 256 / 12) : 0x373744u);
        }
    }
    h = 2166136261u;
    for (i = 0; i < n; i++)
        h = (h ^ w[i]) * 16777619u;
    if (key == fa_grid_key && h == fa_grid_h)
        return;
    was_fx = (int)(fa_grid_key >> 20) & 1;
    was_sel = (int)(fa_grid_key >> 16) & 15;
    sweep = fa_grid_key == 0xFFFFFFFFu ? FGRID_DOWN : fx && !was_fx ? FGRID_UP
          : sel != was_sel ? (sel == ((was_sel + 1) & (FP_PARTS - 1)) ? FGRID_RIGHT : FGRID_LEFT)
          : !fx && was_fx ? FGRID_DOWN : FGRID_NONE;
    fa_grid_key = key;
    fa_grid_h = h;
    fa_grid_n++;
    if (!fx && !drums)
        fgrid_colours(0xFFFFFFu, pc, 0x373744u);
    fgrid_screen(w, n, sweep);
}

static void fa_pad(uint32_t now)
{
    static const int8_t BEND[6] = {48, 2, 12, 24, 48, 96};
    uint32_t to = 0;
    int32_t g, h, k, o;
    int set;
    if (FM1B_BLE_CENTRAL && btdev_ready())
        to = TO_BLE_DEV;
    else if (plat_usb_host_state() == USBH_CONNECTED)
        to = TO_USB;
    if (to != fa_pad_to) {               /* linked, gone, or moved from one way in to the other */
        if (fa_pad_to) {
            fpad_link(0, now);
            fgrid_link(0, now);
            if (fpp_st.fx_layer)
                fa_post(PE_SIDE_HOLD, 0, 1000);          /* (gone with the button down: the effects let go) */
        }
        fa_pad_set = 0;
        fa_pad_to = to;
        fpad_hook = fgrid_hook;
        if (to) {
            fpad_link(1, now);
            fgrid_link(1, now);
        }
    }
    while (fa_sx_r != fa_sx_w) {         /* what the pad said */
        uint32_t r = fa_sx_r % FA_SX_N;
        fpad_rx(fa_sx[r], fa_sx_len[r], now);
        fa_sx_r = fa_sx_r + 1u;
    }
    if (!to) {
        fpp_set.pad_link = 0;
        fpp_set.slide_rel = 0;
        return;
    }
    fpp_pad_wants(&g, &h, &k, &o);       /* what the pad shows: the part's grid, FINGERPAINT's key, scale, octave */
    fpad_want(FPAD_GRID, g);
    fpad_want(FPAD_HIDE, h);
    fpad_want(FPAD_KEY, k);
    fpad_want(FPAD_OCTAVE, o);
    fpad_want(FPAD_SCALE, fpad_scale_id(fa_set.scale));
    fpad_want(FPAD_BEND, BEND[fa_set.bend < 6u ? fa_set.bend : 0]);
    fpad_want(FPAD_SLIDE_MODE, fa_set.slide_abs ? 0 : 2);   /* FROM THE MIDDLE: where the finger is; else from the touch */
    fpad_want(FPAD_MPE, fa_set.mpe == 2u ? 2 : 1);          /* (MPE OFF: the pad in single-channel mode, as asked) */
    fpad_feel(fa_set.feel);
    {
        uint32_t room = plat_midi_out_room(to);
        if (room >= 8u) {                /* (a setting is six packets: one at a time, when they all fit) */
            uint8_t m[256];
            int n = fpad_next(now, m);
            if (!n && room >= 34u) {     /* FINGERPAINT GRID's packets: up to 96 bytes (32 packets), what the queue has room for */
                int cap = (int)(room - 2u) * 3;
                n = fgrid_next(now, m, cap > 96 ? 96 : cap);
            }
            if (n > 0)
                fa_sysex_send(m, n, to);
        }
    }
    set = fpad.answers == FPAD_ASK_YES || fpad.answers == FPAD_ASK_API;
    fa_pad_set = set && fa_set.mpe != 2u;            /* (MPE OFF: the pad is read as a keyboard, as asked) */
    fpp_set.pad_link = set;
    fpp_set.slide_rel = set && fpad.got[FPAD_SLIDE_MODE] == 2;
    fa_grid(now);
    if (fgrid.state == FGRID_ON)         /* (FINGERPAINT GRID: the side button goes as PE_SIDE_HOLD, fa_grid) */
        fa_ui.side_n = fpad.side_n;
    else if (fpad.side_n != fa_ui.side_n) {   /* the side button (ROLI's own program): the next part (the player says which) */
        fa_ui.side_n = fpad.side_n;
        fa_post(PE_SIDE, 0, 0);
    }
}

#define FA_SURF_MS 60000u                /* a pad that came in by MIDI (through a computer) is named this long after it played */
static int fa_surf(uint32_t now) { return fa_ui.surf_t && now - fa_ui.surf_t < FA_SURF_MS; }

static void fa_link_text(fa_txt *o, uint32_t now)    /* the pad's link in a line */
{
    fa_t0(o);
    if (plat_usb_host_state() == USBH_CONNECTED) {
        const char *nm = plat_usb_host_name();
        fa_ts(o, "PAD: USB ");
        fa_ts(o, nm);
    } else if (FM1B_BLE_CENTRAL && btdev_ready()) {
        fa_ts(o, "PAD: BT ");
        fa_ts(o, btdev_name());
    } else if (FM1B_BLE_CENTRAL && btdev_busy()) {
        fa_ts(o, "LINKING ");
        fa_ts(o, btdev_name());
    } else if (fa_surf(now)) {
        fa_ts(o, "PAD: MIDI IN");
    } else if (fa_ui.hunt_until) {
        fa_ts(o, "LOOKING FOR ");
        fa_ts(o, fa_set.pad_name);
    } else if (fa_ui.usb_on) {
        fa_ts(o, "USB: LOOKING FOR A PAD");
    } else {
        fa_ts(o, fa_ui.page == FA_PG_MAIN ? "NO PAD: PRESS GLO" : "NO PAD LINKED");
    }
}

/* ------------------------------------------------------------------ setup --- */
/* (with a ROLI pad linked, MPE, BEND RANGE, SLIDE, PAD GRID, KEY, SCALE, GRID OCTAVE, FEEL and PAD NOTES are sent to
   the pad too: fa_pad) */
enum { FA_S_MODE, FA_S_KEYS, FA_S_KPRESS, FA_S_AFTER, FA_S_TEMPO, FA_S_MPE, FA_S_BEND, FA_S_SLIDE, FA_S_GRID, FA_S_KEY, FA_S_SCALE,
       FA_S_GOCT, FA_S_FEEL, FA_S_PNOTES, FA_S_VEL, FA_S_SENS, FA_S_BLE, FA_S_AUTO, FA_S_USB, FA_S_ABOUT, FA_S_N };
static const char *const FA_S_NAME[FA_S_N] = {"WAY TO PLAY", "KEYS PLAY", "KEY PRESSURE", "AFTER THE FIRST PASS",
                                              "TEMPO BEFORE A LOOP", "MPE", "BEND RANGE", "SLIDE", "PAD GRID", "KEY",
                                              "SCALE", "GRID OCTAVE", "PAD FEEL", "PAD NOTES", "KEY VELOCITY",
                                              "KEY PRESSURE FEEL", "BLUETOOTH", "AUTO LINK", "USB PORT", "VERSION"};

static int32_t fa_step(uint8_t *p, int32_t d, int32_t max)   /* a setting moved by d within 0..max */
{
    int32_t v = clamp((int32_t)*p + d, 0, max);
    if (v != (int32_t)*p) {
        *p = (uint8_t)v;
        fa_dirty = 1;
    }
    return v;
}
static int32_t fa_step8(int8_t *p, int32_t d, int32_t lo, int32_t hi)
{
    int32_t v = clamp((int32_t)*p + d, lo, hi);
    if (v != (int32_t)*p) {
        *p = (int8_t)v;
        fa_dirty = 1;
    }
    return v;
}

/* setup row it: moved by d (0: only read), and its value as text */
static void fa_item(int it, int32_t d, fa_txt *o)
{
    static const char *const KEYS[FP_PARTS + 1] = {"THE SELECTED PART", "PART 1", "PART 2", "PART 3", "PART 4"};
    static const char *const MPE[3] = {"AUTO", "EVERY CHANNEL", "OFF"};
    static const char *const BEND[6] = {"AUTO", "2", "12", "24", "48", "96"};
    static const char *const ONOFF[2] = {"OFF", "ON"};
    int32_t v;
    fa_t0(o);
    switch (it) {
    case FA_S_MODE:
        v = fa_step(&fa_set.mode, d, FPM_MODES - 1);
        fa_ts(o, FPP_MODE_NAME[v]);
        if (fa_mode_for(v) != v)                     /* (kept for when a pad links; DUO meanwhile) */
            fa_ts(o, " (NEEDS A PAD)");
        break;
    case FA_S_KEYS:
        fa_ts(o, KEYS[fa_step(&fa_set.keys_part, d, FP_PARTS)]);
        break;
    case FA_S_KPRESS:
        fa_ts(o, ONOFF[fa_step(&fa_set.key_press, d, 1)]);
        break;
    case FA_S_AFTER:
        fa_ts(o, fa_step(&fa_set.after, d, 1) ? "NEXT LAYER" : "PLAY");
        break;
    case FA_S_TEMPO:                                 /* (a first loop sets its own; a field that plays before one goes by this) */
        v = clamp((int32_t)fa_set.tempo + d, FA_TEMPO_LO, FA_TEMPO_HI);
        if (v != (int32_t)fa_set.tempo) {
            fa_set.tempo = (uint8_t)v;
            fa_dirty = 1;
        }
        fa_ti(o, v);
        if (fp_st.master_len > 0) {
            fa_ts(o, " (LOOPS: ");
            fa_ti(o, (int32_t)(fp_st.bpm + 0.5f));
            fa_ts(o, ")");
        }
        break;
    case FA_S_MPE:
        fa_ts(o, MPE[fa_step(&fa_set.mpe, d, 2)]);
        break;
    case FA_S_BEND:
        v = fa_step(&fa_set.bend, d, 5);
        fa_ts(o, BEND[v]);
        if (!v) {                                    /* what the pad said, or 48 */
            fa_ts(o, " (");
            fa_ti(o, fpp_st.bend_st);
            fa_ts(o, ")");
        }
        break;
    case FA_S_SLIDE:
        fa_ts(o, fa_step(&fa_set.slide_abs, d, 1) ? "FROM THE MIDDLE" : "FROM THE TOUCH");
        break;
    case FA_S_GRID:
        v = fa_step(&fa_set.grid, d, LY_N);
        if (!v)
            fa_ts(o, "AS THE PAD: ");
        fa_ts(o, FPP_LAYOUT_NAME[v ? v - 1 : clamp(fpp_st.layout, 0, LY_N - 1)]);
        break;
    case FA_S_KEY:
        fa_ts(o, FPP_KEY_NAME[fa_step(&fa_set.key, d, 11)]);
        break;
    case FA_S_SCALE:
        fa_ts(o, FPP_SCALE_NAME[fa_step(&fa_set.scale, d, FPP_SCALES - 1)]);
        break;
    case FA_S_GOCT:
        fa_tsigned(o, fa_step8(&fa_set.grid_oct, d, -2, 2));
        break;
    case FA_S_FEEL: {                                /* how hard the pad has to be played: our curves and its own */
        static const char *const FEEL[3] = {"SOFT", "MEDIUM", "FIRM"};
        fa_ts(o, FEEL[fa_step(&fa_set.feel, d, 2)]);
        break;
    }
    case FA_S_PNOTES:
        fa_ts(o, fa_step(&fa_set.pad_notes, d, 1) ? "SCALE ONLY" : "ALL, SCALE LIT");
        break;
    case FA_S_VEL:
        v = fa_step8(&fa_set.curve, d, -5, 5);
        touch_curve(v);
        fa_tsigned(o, v);
        break;
    case FA_S_SENS:
        v = fa_step8(&fa_set.sens, d, -5, 5);
        touch_sens(v);
        fa_tsigned(o, v);
        break;
    case FA_S_BLE:
        v = !fa_set.ble_off;
        if ((d > 0 && !v) || (d < 0 && v)) {
            v = !v;
            fa_set.ble_off = (uint8_t)!v;
            fa_dirty = 1;
            plat_ble_enable(v);
        }
        fa_ts(o, ONOFF[v]);
        break;
    case FA_S_AUTO:
        fa_ts(o, ONOFF[fa_step(&fa_set.auto_link, d, 1)]);
        break;
    case FA_S_USB:
        v = fa_set.usb_host;
        if (fa_step(&fa_set.usb_host, d, 1) != v)
            fa_usb_host(fa_set.usb_host);
        fa_ts(o, fa_set.usb_host ? "A PAD (POWERED HUB)" : "COMPUTER");
        break;
    default:
        fa_ts(o, "FM-1 " APP_VERSION);
        break;
    }
    if (d)
        fa_apply();
}

/* ------------------------------------------------------------------ input --- */
static uint8_t *fa_knob(int page, int i, int part, const char **name)    /* knob i of a page: its setting and name */
{
    static const char *const NAME[FA_KP_N][4] = {{"TONE", "SPACE", "PRESS", "SLIDE"},
                                                 {"ATTACK", "RELEASE", "BEND", "PAN"},
                                                 {"GLIDE", "VIBRATO", "DELAY", "TREMOLO"},
                                                 {"PART 1", "PART 2", "PART 3", "PART 4"},
                                                 {"DEPTH", "ECHO", "REVERB", "DRIVE"},
                                                 {"DENSITY", "DRIFT", "RATE", "STAY BARS"}};
    fa_part_t *p = &fa_set.part[part & 3];
    *name = NAME[page][i];
    switch (page) {
    case FA_KP_PLAY:
        return i == 0 ? &p->tone : i == 1 ? &p->space : i == 2 ? &p->press : &p->slide;
    case FA_KP_SOUND:
        return i == 0 ? &p->attack : i == 1 ? &p->release : i == 2 ? &p->glide : &p->pan;
    case FA_KP_MOTION:
        return i == 0 ? &p->porta : i == 1 ? &p->vib : i == 2 ? &p->vdelay : &p->trem;
    case FA_KP_MIX:
        return &fa_set.part[i].level;
    case FA_KP_DICE:
        return i == 0 ? &p->density : i == 1 ? &p->drift : i == 2 ? &p->rate : &p->stay;
    default:
        return i == 0 ? &fa_set.fx_depth : i == 1 ? &fa_set.echo : i == 2 ? &fa_set.reverb : &fa_set.drive;
    }
}

static int32_t fa_knob_max(int page, int i)          /* a knob runs 0..100, but a field's step and its paint's stay: a click each */
{
    return page != FA_KP_DICE || i < 2 ? 100 : i == 2 ? FP_RATES - 1 : FP_STAYS - 1;
}

static void fa_knob_text(fa_txt *o, int page, int i, uint32_t v)
{
    fa_t0(o);
    if (!fa_here && page == FA_KP_PLAY && i == 3) {  /* SLIDE with no pad: the slide itself, from the middle */
        fa_tsigned(o, (int32_t)v - 50);
        return;
    }
    if (!fa_here && page == FA_KP_SOUND && i == 2) { /* BEND: how far a finger's glide bends, so a pad's */
        fa_ts(o, "PAD");
        return;
    }
    if (page == FA_KP_DICE && i == 2) {              /* RATE: 1/4 .. 1/32 */
        fa_ts(o, FP_RATE_NAME[v < FP_RATES ? v : 0u]);
    } else if (page == FA_KP_DICE && i == 3) {       /* STAY BARS: 1 2 4 8 16 ALWAYS */
        static const uint8_t BARS[FP_STAYS] = {1, 2, 4, 8, 16, 0};
        if (v < FP_STAYS - 1u)
            fa_ti(o, BARS[v]);
        else
            fa_ts(o, "ALWAYS");
    } else if (page == FA_KP_MOTION && (i == 0 || i == 2)) {   /* GLIDE (added to the sound's own) and DELAY: in ms */
        int32_t ms = i == 0 ? (int32_t)(v * v * 6u / 100u) : (int32_t)v * 12;
        if (ms < 1)
            ms = 1;
        if (i == 0 && v == 0u) {
            fa_ts(o, "OFF");
        } else {
            fa_ti(o, ms);
            fa_ts(o, "MS");
        }
    } else if (page == FA_KP_SOUND && i == 3) {      /* PAN: L50 .. C .. R50 */
        if (v == 50u)
            fa_ts(o, "C");
        else {
            fa_ts(o, v < 50u ? "L" : "R");
            fa_ti(o, v < 50u ? 50 - (int32_t)v : (int32_t)v - 50);
        }
    } else {
        fa_ti(o, (int32_t)v);
    }
}

static void fa_kpage(int32_t d)          /* the knobs' page: PLAY, SOUND, MOTION, MIX, FX, DICE and round */
{
    fa_set.kpage = (uint8_t)(((int32_t)fa_set.kpage + (d < 0 ? FA_KP_N - 1 : 1)) % FA_KP_N);
    app_say("KNOBS", FA_KP_NAME[fa_set.kpage]);
}

static void fa_turn(int enc, int32_t e, uint32_t now)
{
    int sel = fp_sel & 3;
    fa_txt t, s2;
    if (fa_ui.page == FA_PG_SETUP) {
        if (enc == EN_SELECT) {
            fa_ui.row = (uint8_t)clamp((int32_t)fa_ui.row + e, 0, FA_S_N - 1);
            if (fa_ui.row < fa_ui.top)
                fa_ui.top = fa_ui.row;
            if (fa_ui.row >= fa_ui.top + FA_ROWS)
                fa_ui.top = (uint8_t)(fa_ui.row - FA_ROWS + 1);
            fa_item(fa_ui.row, 0, &t);
        } else if (enc == EN_K1) {                   /* KNOB 1 alone changes the row: no two knobs do the same */
            fa_item(fa_ui.row, e, &t);
        } else {
            return;
        }
        if (ann_on())
            ann_say(FA_S_NAME[fa_ui.row], t.t, ANN_NOW);
        return;
    }
    if (fa_ui.page == FA_PG_LINK) {
        if (enc == EN_SELECT) {
            char name[21];
            btdev_choose(btdev_pick() + e);
            if (ann_on() && btdev_found(btdev_pick(), name, 0))
                ann_say("PAD", name, ANN_NOW);
        } else if (enc == EN_K1) {                   /* KNOB 1 to the right: the USB port hosts a pad */
            fa_item(FA_S_USB, e > 0 ? 1 : -1, &t);
            app_say("USB PORT", fa_set.usb_host ? "A PAD" : "COMPUTER");
        }
        return;
    }
    if (enc == EN_SELECT && (fa_ui.btn >> B_FX & 1u)) {  /* FX held: the selected part's dice. Another number, another
                                                            way through the same loop or paint; the old number, the old way */
        fa_part_t *p = &fa_set.part[sel];
        int32_t v = clamp((int32_t)p->dice + e, 1, FP_DICE);
        fa_post(PE_FX_USED, 0, 0);                  /* (letting FX go is no tap now) */
        if (v != (int32_t)p->dice) {
            p->dice = (uint8_t)v;
            fa_dirty = 1;
            fa_apply();
        }
        fa_t0(&t);
        fa_part_text(&t, sel);
        fa_ts(&t, " DICE");
        fa_t0(&s2);
        fa_ti(&s2, v);
        app_say(t.t, s2.t);
    } else if (enc == EN_SELECT) {
        fa_post(PE_SELECT, clamp(sel + e, 0, FP_PARTS - 1), 0);
    } else if (enc == EN_ALGO) {
        fa_kpage(e);
    } else if (enc == EN_PRESET) {
        fa_part_t *p = &fa_set.part[sel];
        int32_t v = clamp((int32_t)p->sound + e, 0, FP_SOUNDS - 1);
        if (v != (int32_t)p->sound) {
            p->sound = (uint8_t)v;
            fa_dirty = 1;
            fa_apply();
        }
        fa_t0(&t);
        fa_part_text(&t, sel);
        app_say(t.t, fp_sound_name(v));
    } else if (enc >= EN_K1 && enc <= EN_K4) {
        const char *name;
        int i = enc - EN_K1;
        uint8_t *p = fa_knob(fa_set.kpage, i, sel, &name);
        int32_t max = fa_knob_max(fa_set.kpage, i);
        int32_t v;
        if (!fa_here && fa_set.kpage == FA_KP_SOUND && i == 2) {    /* (the keys do not glide) */
            app_say("BEND", "NEEDS A PAD");
            return;
        }
        v = clamp((int32_t)*p + (max < 100 ? e : e * (e > 2 || e < -2 ? 4 : 2)), 0, max);
        if (v != (int32_t)*p) {
            *p = (uint8_t)v;
            fa_dirty = 1;
            fa_apply();
        }
        fa_ui.knob_t[i] = now | 1u;
        if (ann_on()) {
            fa_txt s;
            fa_t0(&s);
            if (fa_set.kpage == FA_KP_DICE && i == 3) {  /* "STAY 4 BARS" */
                fa_ts(&s, "STAY ");
                fa_ts(&s, FP_STAY_NAME[v]);
            } else {
                fa_ts(&s, name);
                fa_ts(&s, " ");
                fa_knob_text(&t, fa_set.kpage, i, (uint32_t)v);
                fa_ts(&s, t.t);
            }
            ann_later(s.t, 0, 300u, now);
        }
    }
}

static void fa_page(int page)
{
    fa_ui.page = (uint8_t)page;
    fa_ui.all = 1;
    app_say(page == FA_PG_LINK ? "PAD LINK" : page == FA_PG_SETUP ? "SETUP" : page == FA_PG_CHECK ? "PAD CHECK" : APP_NAME,
            page == FA_PG_LINK ? "SAVE LINKS" : page == FA_PG_SETUP ? "SELECT + KNOB 1" : page == FA_PG_CHECK ? "PLAY THE PAD" : "");
}

/* OCT- / OCT+: the keys an octave down or up, and the pad's grid with them (its lights move). FX held: the key a
   semitone down or up (the pad relights). Both at once: back to the middle */
static void fa_octave(int32_t d, uint32_t btn)
{
    fa_txt t;
    fa_t0(&t);
    if (btn >> B_FX & 1u) {
        fa_set.key = (uint8_t)((fa_set.key + 12u + (uint32_t)(d > 0 ? 1 : 11)) % 12u);
        fa_dirty = 1;
        fa_post(PE_FX_USED, 0, 0);                   /* (letting FX go is no tap now) */
        fa_apply();
        app_say("KEY", FPP_KEY_NAME[fa_set.key]);
        return;
    }
    if (btn >> (d > 0 ? B_OCTDN : B_OCTUP) & 1u) {   /* the other one is held too */
        fa_step8(&fa_set.octave, -fa_set.octave, -2, 2);
        fa_step8(&fa_set.grid_oct, -fa_set.grid_oct, -2, 2);
    } else {
        fa_step8(&fa_set.octave, d, -2, 2);
        fa_step8(&fa_set.grid_oct, d, -2, 2);
    }
    fa_apply();
    fa_tsigned(&t, fa_set.octave);
    app_say("OCTAVE", t.t);
}

static void fa_leds(uint32_t btn, uint32_t keys, uint32_t now)
{
    static const uint8_t WK[16] = PLAT_WHITE_KEYS, BK[11] = PLAT_BLACK_KEYS;
    uint32_t b = 0, kl = 0, i, mask = fp_fx_mask;
    int sel = fp_sel & 3, rec = 0, run = fp_st.running && fp_st.master_len > 0;
    uint32_t blink = (now >> 8) & 1u;
    for (i = 0; i < FP_PARTS; i++)
        if (fp_st.state[i] == PS_REC || fp_st.state[i] == PS_DUB)
            rec = 1;
    b |= 1u << (B_SEL + sel);
    if (fp_st.state[sel] == PS_REC || fp_st.state[sel] == PS_DUB)
        b |= 1u << B_REC;
    if (run)
        b |= 1u << B_PLAY;
    if ((btn >> B_FX & 1u) || mask)
        b |= 1u << B_FX;
    if (fa_dirty)
        b |= 1u << B_SAVE;
    if (fa_ui.page != FA_PG_MAIN)
        b |= 1u << B_GLO;
    fa_ui.field_keys = 0;
    if (fpp_keys_are_jobs()) {           /* the keys as the loop pedal: what is on, lit */
        for (i = 0; i < 16u; i++)
            if (mask >> i & 1u)
                kl |= 1u << WK[i];
        for (i = 0; i < FP_PARTS; i++) {
            int st = fp_st.state[i];
            if (st == PS_PLAY || ((st == PS_REC || st == PS_DUB) && blink))
                kl |= 1u << BK[i];
            if (fp_prm.part[i].mute)
                kl |= 1u << BK[4u + i];
        }
        if (run)
            kl |= 1u << BK[10];
    } else {                             /* the keys as keys: the held ones, and the notes of the field of the part they play */
        int kp = fpp_keys_part(), n = fp_st.f_n[kp], base = fpp_key_note(0);
        uint32_t fk = 0;
        if (!fp_sound_is_drums(fa_set.part[kp].sound))
            for (i = 0; i < (uint32_t)n && i < FP_FIELD; i++) {
                int k = fp_st.f_note[kp][i] - base;
                if (k >= 0 && k < (int)NKEYS)
                    fk |= 1u << k;
            }
        fa_ui.field_keys = fk;
        kl = keys | fk;
    }
    plat_play_red(rec);
    plat_glow(1);
    plat_leds(b, kl);
}

/* The keys and the player's buttons (FX, the parts, REC, PLAY, SEQ) are read in the 1 kHz tick, not in the main
 * loop: on the FM-1 a frame of the screen takes up to ~77 ms and the main loop stalls 26 ms a second without USB, so
 * a note, or the REC press that sets a loop's length, read there came late by that much, each time by another
 * amount. The buttons before the keys: FX then a key a moment later is FX's key, as it was played */
static uint32_t fa_tick_btn;             /* the player's buttons held at the last tick */
#define FA_TICK_BTNS (1u << B_FX | 1u << B_SEL | 1u << B_ENV | 1u << B_LFO | 1u << B_EDIT | 1u << B_REC | 1u << B_PLAY \
                      | 1u << B_SEQ)

void app_tick(void)
{
    uint32_t keys, btn, k;
    if (!fa_tick_on)
        return;
    btn = plat_buttons() & FA_TICK_BTNS;
    for (k = 0; k < NB; k++) {
        uint32_t bit = 1u << k;
        int down = (btn & bit) != 0u;
        if (down == ((fa_tick_btn & bit) != 0u))
            continue;
        if (k == B_FX)
            fpp_post(PE_BTN, PB_FX, down);
        else if (k == B_SEL || k == B_ENV || k == B_LFO || k == B_EDIT)
            fpp_post(PE_BTN, PB_PART1 + (k == B_SEL ? 0 : k == B_ENV ? 1 : k == B_LFO ? 2 : 3), down);
        else if (k == B_REC)
            fpp_post(PE_BTN, PB_REC, down);
        else if (k == B_PLAY)
            fpp_post(PE_BTN, PB_PLAY, down);
        else if (k == B_SEQ)
            fpp_post(PE_BTN, PB_REDO, down);
    }
    fa_tick_btn = btn;
    touch_poll();                        /* the sensed keys' presses, velocities and pressure */
    keys = touch_keys();
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if ((keys & bit) && !(fa_ui.keys & bit)) {
            uint32_t v = touch_vel(k);
            fa_ui.prs[k] = 0;
            fpp_post(PE_KEY, (int)k, (int)(v < 1u ? 1u : v > 127u ? 127u : v));
        } else if (!(keys & bit) && (fa_ui.keys & bit)) {
            fpp_post(PE_KEY, (int)k, 0);
        } else if ((keys & bit) && fa_set.key_press) {
            uint32_t p = touch_pressure(k), was = fa_ui.prs[k];
            if (p != was && (p == 0u || p >= 127u || p > was + 1u || p + 1u < was)) {   /* (a step of one: the sensor's own) */
                fa_ui.prs[k] = (uint8_t)p;
                fpp_post(PE_KPRESS, (int)k, (int)p);
            }
        }
    }
    fa_ui.keys = keys;
}

static void fa_input(uint32_t now)
{
    uint32_t keys = fa_ui.keys, btn = plat_buttons(), k;     /* (the keys as the tick last read them) */
    int32_t e;
    for (k = 0; k < NB; k++) {
        uint32_t bit = 1u << k;
        int down = (btn & bit) != 0u;
        if (down == ((fa_ui.btn & bit) != 0u))
            continue;
        if (FA_TICK_BTNS & bit) {                    /* (the player's buttons: the tick's) */
            continue;
        } else if (k == B_ARP) {                     /* tapped: the way to play, round. Held: SUSTAIN (below) */
            if (down) {
                fa_ui.arp_t = now | 1u;
            } else if (fa_ui.arp_long) {
                fa_post(PE_SUSTAIN, 0, 0);
            } else if (fa_ui.arp_t) {
                if (fa_here)
                    fa_set.mode = (uint8_t)((fa_set.mode + 1u) % FPM_MODES);
                else                                 /* no pad: the two ways the keys play alone */
                    fa_set.mode = fa_mode == FPM_DUO ? FPM_FIELD : FPM_DUO;
                fa_dirty = 1;
                fa_apply();
                app_say("WAY TO PLAY", FPP_MODE_NAME[fa_mode]);
            }
            if (!down)
                fa_ui.arp_t = fa_ui.arp_long = 0;
        } else if (k == B_HOME) {                    /* tapped: the knobs' next page, or back. Held: PAD CHECK */
            if (down) {
                fa_ui.home_t = now | 1u;
            } else if (!fa_ui.home_long && fa_ui.home_t) {
                if (fa_ui.page != FA_PG_MAIN)
                    fa_page(FA_PG_MAIN);
                else
                    fa_kpage(1);
            }
            if (!down)
                fa_ui.home_t = fa_ui.home_long = 0;
        } else if (k == B_SAVE) {                    /* tapped: the settings. Held: the loops too (fa_keep_ask). LINK: link */
            if (down && fa_ui.page == FA_PG_LINK)
                fa_link_save();
            else if (down)
                fa_ui.save_t = now | 1u;
            else if (fa_ui.save_t && !fa_ui.save_long) {
                if (fa_store() == 0)
                    app_say("SAVED", "HOLD: + LOOPS");
                else
                    app_say("SAVE", "FAILED");
            }
            if (!down)
                fa_ui.save_t = fa_ui.save_long = 0;
        } else if (!down) {
            continue;
        } else if (k == B_GLO) {
            fa_page((fa_ui.page + 1) % FA_PG_N);
        } else if (k == B_OCTDN) {
            fa_octave(-1, btn);
        } else if (k == B_OCTUP) {
            fa_octave(1, btn);
        }
    }
    if (fa_ui.arp_t && !fa_ui.arp_long && (int32_t)(now - fa_ui.arp_t) >= 250) {   /* ARP held: what lets go rings on (signed: the mark is now | 1) */
        fa_ui.arp_long = 1;
        fa_post(PE_SUSTAIN, 1, 0);
    }
    if (fa_ui.save_t && !fa_ui.save_long && (int32_t)(now - fa_ui.save_t) >= (int32_t)FA_KEEP_HOLD) {   /* SAVE held */
        fa_ui.save_long = 1;
        fa_keep_ask(now);
    }
    if (fa_ui.home_t && !fa_ui.home_long && (int32_t)(now - fa_ui.home_t) >= 600) {   /* HOME held: what the pad sends, as it sends it */
        fa_ui.home_long = 1;
        fa_page(FA_PG_CHECK);
    }
    for (k = 0; k < NE; k++)
        if ((e = plat_enc((int)k)) != 0)
            fa_turn((int)k, e, now);
    fa_ui.btn = btn;
    fa_leds(btn, keys, now);
}

void app_input_only(void) { fa_input(plat_ms()); }

/* ------------------------------------------------------------------- draw --- */
/* The screen, in strips no bigger than the canvas (app.h APP_CANVAS_PX): the header (28 rows), the pad's picture
 * (120 x 120, in two halves) with the four parts beside it, the four knobs, two status lines. A strip is drawn again
 * only when what it shows has changed. */
#define FA_PX 4                          /* the pad's picture: its left, its top, its side */
#define FA_PY 32
#define FA_PAD 120
#define FA_PG 24                         /* the paint: spots a side, 5 pixels each */
static uint8_t fa_pi[FA_PG * FA_PG], fa_pp[FA_PG * FA_PG];   /* how bright each spot still is, and whose paint it is */
static const uint8_t FA_RGB[FP_PARTS][3] = {{255, 96, 110}, {255, 190, 64}, {90, 225, 150}, {100, 170, 255}};

static uint16_t fa_col(int part, uint32_t lvl)       /* a part's colour, at a brightness of 0..16 */
{
    const uint8_t *c = FA_RGB[part & 3];
    uint32_t r = c[0] * lvl >> 4, g = c[1] * lvl >> 4, b = c[2] * lvl >> 4;
    return RGB(r, g, b);
}

static void fa_disc(int32_t cx, int32_t cy, int32_t rad, uint16_t c)
{
    int32_t dy, w = rad;
    for (dy = 0; dy <= rad; dy++) {      /* a row and its mirror; the half width shrinks as the rows go out */
        while (w > 0 && w * w + dy * dy > rad * rad + rad)
            w--;
        cv_rect(cx - w, cy - dy, 2 * w + 1, 1, c);
        if (dy)
            cv_rect(cx - w, cy + dy, 2 * w + 1, 1, c);
    }
}

/* the paint fades, and every sounding note leaves some where it is; -> something is still to be seen moving */
static int fa_paint_step(void)
{
    int alive = 0, i, g = fpp_grid_n();
    for (i = 0; i < FA_PG * FA_PG; i++) {
        uint32_t v = fa_pi[i];
        if (v) {
            fa_pi[i] = (uint8_t)(v - 1u - (v >> 3));
            alive = 1;
        }
    }
    for (i = 0; i < FP_VOICES; i++) {
        int part = fp_st.v_part[i];
        float u, w, pr = fp_st.v_press[i];
        int32_t x, y, lvl;
        if (part < 0 || part >= FP_PARTS || fp_st.v_amp[i] < 0.004f)
            continue;
        alive = 1;
        fpp_note_pos(part, fp_st.v_note[i], fp_st.v_pitch[i], &u, &w);
        x = (int32_t)(u * (float)FA_PG / (float)g);
        y = (int32_t)(w * (float)FA_PG / (float)g);
        if (x < 0 || x >= FA_PG || y < 0 || y >= FA_PG)
            continue;
        lvl = 24 + (int32_t)((pr < 0.0f ? 0.0f : pr > 1.0f ? 1.0f : pr) * 39.0f);
        if ((uint32_t)lvl >= fa_pi[y * FA_PG + x]) {
            fa_pi[y * FA_PG + x] = (uint8_t)lvl;
            fa_pp[y * FA_PG + x] = (uint8_t)part;
        }
    }
    if (fpp_st.shaping || fpp_st.fingers)
        alive = 1;
    for (i = 0; i < FP_PARTS; i++)       /* a field's paint fades, and its step goes round */
        if (fp_st.f_n[i])
            alive = 1;
    return alive;
}

/* the pad as it is played: its grid with the scale lit (a kit: its drums; SHAPE FX: the effects), the paint, a dot
 * for every sounding note – as big as it is pressed, moved by its glide, in its part's colour */
static void fa_pad_scene(void)
{
    int g = fpp_grid_n(), cs = FA_PAD / g, sel = fp_sel & 3, mode = fa_mode, c, r, i;
    int kit = fp_sound_is_drums(fa_set.part[sel].sound);
    uint32_t mask = fp_fx_mask;
    for (r = 0; r < g; r++)
        for (c = 0; c < g; c++) {
            int idx = c + r * g, x = c * cs, y = FA_PAD - (r + 1) * cs, lit = 0;
            uint16_t col;
            if (mode == FPM_SHAPEFX) {
                lit = (int)(mask >> (idx & 15) & 1u);
                col = lit ? C_HI : idx < FP_FX ? RGB(46, 46, 54) : RGB(26, 26, 32);
            } else if (kit) {
                col = idx >= 16 ? RGB(22, 22, 28) : (idx >> 2) & 1 ? RGB(40, 40, 48) : RGB(54, 54, 62);
            } else {
                int n = fpp_grid_note(sel, c, r);
                col = fpp_is_root(n) ? fa_col(sel, 6) : fpp_in_scale(n) ? RGB(50, 50, 58) : RGB(22, 22, 28);
            }
            cv_rect(x + 1, y + 1, cs - 2, cs - 2, col);
            if (mode == FPM_SHAPEFX && cs >= 24) {   /* the effect's number in its square */
                fa_txt t;
                fa_t0(&t);
                fa_ti(&t, (idx & 15) + 1);
                cv_text(x + 4, y + 3, &FONT_XS, t.t, lit ? C_BLACK : C_GRAY);
            }
        }
    for (r = 0; r < FA_PG; r++)
        for (c = 0; c < FA_PG; c++) {
            uint32_t v = fa_pi[r * FA_PG + c];
            if (v)
                cv_rect(c * 5, FA_PAD - 5 - r * 5, 5, 5, fa_col(fa_pp[r * FA_PG + c], 2u + (v >> 3)));
        }
    for (i = 0; i < FP_PARTS; i++) {                 /* the fields: a frame round every painted note, as bright as it is heavy */
        int n = fp_st.f_n[i], k;
        float o = 12.0f * (float)fp_prm.part[i].oct + (float)fp_sound_oct(fa_set.part[i].sound);
        for (k = 0; k < n && k < FP_FIELD; k++) {
            int note = fp_st.f_note[i][k], q = cs - 4 - 2 * i;
            float u, w, wt = fp_st.f_w[i][k];
            int32_t x, y;
            uint16_t col = fa_col(i, 5u + (uint32_t)((wt < 0.0f ? 0.0f : wt > 1.0f ? 1.0f : wt) * 11.0f));
            fpp_note_pos(i, note + (int)o, (float)note + o, &u, &w);
            x = clamp((int32_t)(u * (float)cs), 2, FA_PAD - 3) - q / 2;
            y = clamp(FA_PAD - (int32_t)(w * (float)cs), 2, FA_PAD - 3) - q / 2;
            if (q < 6)
                continue;
            cv_rect(x, y, q, 2, col);
            cv_rect(x, y + q - 2, q, 2, col);
            cv_rect(x, y + 2, 2, q - 4, col);
            cv_rect(x + q - 2, y + 2, 2, q - 4, col);
        }
    }
    if (mode == FPM_SHAPE && fpp_st.shaping) {       /* the finger that shapes the keys' notes: glide across, slide up */
        float gl = fpp_st.tm[TM_GLIDE], sl = fpp_st.tm[TM_SLIDE], pr = fpp_st.tm[TM_PRESS];
        int32_t x = clamp(60 + (int32_t)(gl * 5.0f), 2, FA_PAD - 3), y = clamp(60 - (int32_t)(sl * 55.0f), 2, FA_PAD - 3);
        cv_rect(x, 0, 1, FA_PAD, C_AMB);
        cv_rect(0, y, FA_PAD, 1, C_AMB);
        fa_disc(x, y, 4 + (int32_t)((pr < 0.0f ? 0.0f : pr > 1.0f ? 1.0f : pr) * 14.0f), C_WHITE);
    }
    for (i = 0; i < FP_VOICES; i++) {
        int part = fp_st.v_part[i];
        float u, w, pr = fp_st.v_press[i], sl = fp_st.v_slide[i], amp = fp_st.v_amp[i];
        int32_t x, y, rad;
        if (part < 0 || part >= FP_PARTS || amp < 0.004f)
            continue;
        fpp_note_pos(part, fp_st.v_note[i], fp_st.v_pitch[i], &u, &w);
        pr = pr < 0.0f ? 0.0f : pr > 1.0f ? 1.0f : pr;
        sl = sl < -1.0f ? -1.0f : sl > 1.0f ? 1.0f : sl;
        x = clamp((int32_t)(u * (float)cs), 2, FA_PAD - 3);         /* (a long glide: it stays at the picture's edge) */
        y = clamp(FA_PAD - (int32_t)(w * (float)cs), 2, FA_PAD - 3);
        rad = clamp(3 + (int32_t)(pr * (float)(cs / 2 - 4)), 3, 28);
        fa_disc(x, y, rad, fa_col(part, fp_st.v_loop[i] ? 8u : amp > 0.3f ? 16u : 12u));
        cv_rect(x - 1, y - (int32_t)(sl * (float)rad) - 1, 3, 3, C_WHITE);   /* its slide: a spark up or down the dot */
    }
}

static void fa_draw_pad(int all)
{
    int alive = fa_paint_step();
    uint32_t h = 2166136261u, b;
    h = fa_h(h, (uint32_t)fpp_grid_n());
    h = fa_h(h, (uint32_t)fpp_st.layout);
    h = fa_h(h, (uint32_t)(fp_sel & 3));
    h = fa_h(h, fa_mode);
    h = fa_h(h, fa_set.key);
    h = fa_h(h, fa_set.scale);
    h = fa_h(h, (uint32_t)(fa_set.grid_oct + 8));
    h = fa_h(h, fa_set.part[fp_sel & 3].sound);
    h = fa_h(h, fa_mode == FPM_SHAPEFX ? fp_fx_mask : 0u);
    if (!all && !alive && h == fa_ui.h_pad)
        return;
    fa_ui.h_pad = alive ? 0u : h;        /* (once more when it has all faded) */
    for (b = 0; b < 2u; b++) {           /* two halves, each within the canvas */
        cv_begin(FA_PAD, FA_PAD / 2, C_BLACK);
        cv_oy = -(int32_t)(b * (FA_PAD / 2));
        fa_pad_scene();
        cv_oy = 0;
        cv_blit(FA_PX, FA_PY + b * (FA_PAD / 2));
    }
}

/* a part: its number and sound, what its loop does, where the loop is, how loud it is */
static void fa_draw_tile(int i, int all)
{
    int st = fp_st.state[i], sel = (fp_sel & 3) == i, mute = fp_prm.part[i].mute, takes = fp_st.takes[i];
    int32_t len = fp_st.len[i], pos = fp_st.pos[i], bar = 0, pk;
    int field = fp_st.f_n[i], fstep = fp_st.f_step[i], fsteps = fp_st.f_steps[i];
    float peak = fp_st.peak[i];
    uint32_t h = 2166136261u;
    fa_txt t;
    if (len > 0 && pos >= 0)
        bar = clamp((int32_t)((float)pos / (float)len * 96.0f), 0, 96);
    else if (field && fstep >= 0 && fsteps > 0)      /* no loop: where its field is in the phrase */
        bar = clamp((int32_t)((float)(fstep + 1) / (float)fsteps * 96.0f), 1, 96);
    pk = clamp((int32_t)((peak < 0.0f ? 0.0f : peak > 1.0f ? 1.0f : peak) * 26.0f), 0, 26);
    h = fa_h(h, (uint32_t)st);
    h = fa_h(h, (uint32_t)sel);
    h = fa_h(h, (uint32_t)mute);
    h = fa_h(h, (uint32_t)takes);
    h = fa_h(h, (uint32_t)bar);
    h = fa_h(h, (uint32_t)pk);
    h = fa_h(h, fa_set.part[i].sound);
    h = fa_h(h, (uint32_t)field);
    if (!all && h == fa_ui.h_tile[i])
        return;
    fa_ui.h_tile[i] = h;
    cv_begin(108, 30, sel ? RGB(34, 34, 40) : C_BLACK);
    cv_rect(0, 1, 4, 27, fa_col(i, sel ? 16u : 7u));
    fa_t0(&t);
    fa_ti(&t, i + 1);
    fa_ts(&t, " ");
    fa_ts(&t, fp_sound_name(fa_set.part[i].sound));
    cv_text(9, 1, &FONT_XS, t.t, sel ? C_WHITE : C_GRAY);
    fa_t0(&t);
    if (st == PS_REC) {
        fa_ts(&t, "REC");
    } else if (st == PS_DUB) {
        fa_ts(&t, "LAYER ");
        fa_ti(&t, takes + 1);
    } else if (st == PS_PLAY) {
        fa_ts(&t, mute ? "MUTED" : "LOOP");
        if (takes > 1) {
            fa_ts(&t, " x");
            fa_ti(&t, takes);
        }
        if (field && !mute)
            fa_ts(&t, " + FIELD");
    } else {
        fa_ts(&t, mute ? "MUTED" : field ? "FIELD" : "EMPTY");
    }
    cv_text(9, 13, &FONT_XS, t.t,
            st == PS_REC || st == PS_DUB ? RGB(255, 80, 70) : (st == PS_PLAY || field) && !mute ? C_HI : C_DIM);
    if (bar)
        cv_rect(9, 27, bar, 2, fa_col(i, mute ? 6u : 14u));
    if (pk)
        cv_rect(104, 28 - pk, 3, pk, fa_col(i, 14u));
    cv_blit(128, FA_PY + 30u * (uint32_t)i);
}

/* the four knobs: what each one turns on this page, and its value (lit while it is turned) */
static void fa_draw_knobs(uint32_t now, int all)
{
    int sel = fp_sel & 3, i;
    uint32_t h = 2166136261u, lit[4];
    h = fa_h(h, fa_set.kpage);
    h = fa_h(h, (uint32_t)sel);
    h = fa_h(h, fa_here);
    for (i = 0; i < 4; i++) {
        const char *name;
        lit[i] = fa_ui.knob_t[i] && now - fa_ui.knob_t[i] < 700u;
        h = fa_h(h, *fa_knob(fa_set.kpage, i, sel, &name));
        h = fa_h(h, lit[i]);
    }
    if (!all && h == fa_ui.h_knob)
        return;
    fa_ui.h_knob = h;
    cv_begin(240, 32, C_BLACK);
    cv_rect(0, 0, 240, 1, C_LINE);
    for (i = 0; i < 4; i++) {
        const char *name;
        uint8_t *p = fa_knob(fa_set.kpage, i, sel, &name);
        fa_txt t;
        int off = !fa_here && fa_set.kpage == FA_KP_SOUND && i == 2;   /* BEND with no pad: greyed */
        fa_knob_text(&t, fa_set.kpage, i, *p);
        cv_text(6 + i * 60, 3, &FONT_XS, name, off ? C_DIM : fa_set.kpage == FA_KP_MIX ? fa_col(i, 13u) : C_GRAY);
        cv_text(6 + i * 60, 15, &FONT_B, t.t, off ? C_DIM : lit[i] ? C_WHITE : C_HI);
    }
    cv_blit(0, 156);
}

/* the two lines at the foot: the effects that are on or the knobs' page (a list page: what its controls do), the
 * loops' tempo and the keys' octave; then the pad's link and the load */
static void fa_draw_status(uint32_t now, int all)
{
    int sel = fp_sel & 3, i, nfx = 0, first = -1;
    uint32_t mask = fp_fx_mask, h = 2166136261u, cpu = plat_cpu_pct();
    int32_t bpm = fp_st.master_len > 0 ? (int32_t)(fp_st.bpm + 0.5f) : 0;
    fa_txt a, b, c;
    for (i = 0; i < FP_PARTS && !bpm; i++)           /* no loop yet, but a field plays: the tempo it goes by */
        if (fp_st.f_n[i])
            bpm = fa_set.tempo;
    for (i = 0; i < FP_FX; i++)
        if (mask >> i & 1u) {
            if (first < 0)
                first = i;
            nfx++;
        }
    /* the first line */
    fa_t0(&a);
    if (nfx) {
        fa_ts(&a, "FX ");
        fa_ts(&a, FP_FX_NAME[first]);
        if (nfx > 1) {
            fa_ts(&a, " +");
            fa_ti(&a, nfx - 1);
        }
    } else if (fa_ui.page == FA_PG_SETUP) {
        fa_ts(&a, "SELECT: ROW, KNOB 1: VALUE");
    } else if (fa_ui.page == FA_PG_LINK) {
        fa_ts(&a, "GLO: SETUP");
    } else if (fa_ui.page == FA_PG_CHECK) {
        fa_ts(&a, "PLAY THE PAD: ITS VALUES COME IN");
    } else {
        fa_ts(&a, "KNOBS: ");
        fa_ts(&a, FA_KP_NAME[fa_set.kpage]);
        if (fa_set.kpage == FA_KP_DICE) {            /* the part's dice number (FX + SELECT) */
            fa_ts(&a, " ");
            fa_ti(&a, fa_set.part[sel].dice);
        }
        if (fa_set.kpage < FA_KP_MIX || fa_set.kpage == FA_KP_DICE) {
            fa_ts(&a, ", ");
            fa_part_text(&a, sel);
        }
    }
    fa_t0(&b);
    if (fa_ui.page == FA_PG_SETUP) {
        fa_ts(&b, fa_dirty ? "SAVE KEEPS IT" : "HOME: BACK");
    } else {
        if (bpm) {
            fa_ti(&b, bpm);
            fa_ts(&b, " BPM");
        }
        if (fa_set.octave) {
            fa_ts(&b, bpm ? "  OCT " : "OCT ");
            fa_tsigned(&b, fa_set.octave);
        }
    }
    h = fa_hs(fa_hs(h, a.t), b.t);
    h = fa_h(h, (uint32_t)nfx);
    if (all || h != fa_ui.h_sta) {
        fa_ui.h_sta = h;
        cv_begin(240, 24, C_BLACK);
        cv_rect(0, 0, 240, 1, C_LINE);
        cv_text(6, 6, &FONT_XS, a.t, nfx ? C_HI : C_GRAY);
        cv_text(234 - text_w(&FONT_XS, b.t), 6, &FONT_XS, b.t, C_AMB);
        cv_blit(0, 190);
    }
    /* the second line: five times a second (the load's figure would flicker) */
    if (!all && now - fa_ui.sta_t < 200u)
        return;
    fa_ui.sta_t = now;
    fa_link_text(&a, now);
    fa_t0(&c);
    if (fp_voice_limit < FP_VOICES) {    /* voices were shed to keep the sound whole */
        fa_ts(&c, "MAX ");
        fa_ti(&c, fp_voice_limit);
        fa_ts(&c, "  ");
    }
    if (fa_ui.page == FA_PG_SETUP) {     /* the load: on SETUP, not over the playing */
        fa_ts(&c, "CPU ");
        fa_ti(&c, (int32_t)cpu);
    }
    h = fa_hs(fa_hs(2166136261u, a.t), c.t);
    if (all || h != fa_ui.h_stb) {
        int linked = plat_usb_host_state() == USBH_CONNECTED || (FM1B_BLE_CENTRAL && btdev_ready()) || fa_surf(now);
        fa_ui.h_stb = h;
        cv_begin(240, 24, C_BLACK);
        cv_text(6, 4, &FONT_XS, a.t, linked ? C_HI : C_GRAY);
        cv_text(234 - text_w(&FONT_XS, c.t), 4, &FONT_XS, c.t, cpu > 85u ? RGB(255, 80, 70) : C_DIM);
        cv_blit(0, 214);
    }
}

static void fa_draw_head(uint32_t now, int all)
{
    int msg = fa_ui.msg_until && (int32_t)(now - fa_ui.msg_until) < 0;
    uint32_t h = 2166136261u;
    const char *m = FPP_MODE_NAME[fa_mode];
    if (!msg)
        fa_ui.msg_until = 0;
    h = fa_h(h, (uint32_t)msg);
    if (msg)
        h = fa_hs(fa_hs(h, fa_ui.msg[0]), fa_ui.msg[1]);
    h = fa_h(h, fa_mode);
    h = fa_h(h, fa_ui.page);
    h = fa_h(h, (uint32_t)fpp_st.fx_shift);
    if (!all && h == fa_ui.h_head)
        return;
    fa_ui.h_head = h;
    cv_begin(240, 28, C_BLACK);
    if (msg) {
        int32_t x = cv_text(6, 5, &FONT_B, fa_ui.msg[0], C_WHITE);
        cv_text(x + 7, 5, &FONT_B, fa_ui.msg[1], C_HI);
    } else {
        cv_text(6, 5, &FONT_B, fa_ui.page == FA_PG_LINK ? "PAD LINK" : fa_ui.page == FA_PG_SETUP ? "SETUP" : fa_ui.page == FA_PG_CHECK ? "PAD CHECK" : APP_NAME,
                C_WHITE);
        if (fpp_st.fx_shift)
            m = "FX: KEYS = PEDAL";
        cv_text(234 - text_w(&FONT_B, m), 5, &FONT_B, m, C_HI);
    }
    cv_rect(0, 27, 240, 1, C_LINE);
    cv_blit(0, 0);
}

/* a row of a list page: what it is on the left, its value on the right; the picked row lit */
static void fa_row(int i, const char *left, const char *right, int sel, int all)
{
    uint32_t h = fa_hs(fa_hs(2166136261u, left), right);
    h = fa_h(h, (uint32_t)sel);
    if (!all && h == fa_ui.h_row[i])
        return;
    fa_ui.h_row[i] = h;
    cv_begin(240, FA_ROW_H, sel ? RGB(34, 34, 40) : C_BLACK);
    if (sel)
        cv_rect(0, 0, 3, FA_ROW_H, C_HI);
    cv_text(8, 5, &FONT_XS, left, sel ? C_WHITE : C_GRAY);
    cv_text(234 - text_w(&FONT_XS, right), 5, &FONT_XS, right, sel ? C_HI : C_AMB);
    cv_blit(0, FA_PY + (uint32_t)(i * FA_ROW_H));
}

static void fa_draw_setup(int all)
{
    int i;
    for (i = 0; i < FA_ROWS; i++) {
        int it = fa_ui.top + i;
        fa_txt t;
        if (it >= FA_S_N) {
            fa_row(i, "", "", 0, all);
            continue;
        }
        fa_item(it, 0, &t);
        fa_row(i, FA_S_NAME[it], t.t, it == fa_ui.row, all);
    }
}

/* the pad's link: Bluetooth's devices as they are found (SELECT picks one, SAVE links it; SAVE again lets it go), and
 * the USB port (a knob: a computer's, or a pad's behind a powered hub) */
static void fa_draw_link(int all)
{
    char title[32], name[21];
    int i, r = 1, pk;
    fa_txt t;
    if (!FM1B_BLE_CENTRAL || fa_set.ble_off) {
        fa_row(0, "BLUETOOTH IS OFF", "SETUP TURNS IT ON", 0, all);
    } else {
        btdev_title(title);
        fa_row(0, title, "", 0, all);
        if (btdev_busy()) {
            fa_row(r++, btdev_name(), btdev_ready() ? "LINKED" : "LINKING", 1, all);
            fa_row(r++, "SAVE LETS IT GO", "", 0, all);
        } else {
            int cnt = btdev_count(), pick = btdev_pick(), top = pick > 3 ? pick - 3 : 0;
            for (i = top; i < cnt && r <= 4; i++)
                if (btdev_found(i, name, 0))
                    fa_row(r++, name, i == pick ? "SAVE LINKS IT" : "", i == pick, all);
            if (!cnt) {
                if (plat_usb_host_state() == USBH_CONNECTED)
                    fa_row(r++, "THE PAD IS ON THE USB PORT", "", 0, all);
                else
                    fa_row(r++, "TURN THE PAD ON", "AND ITS BLUETOOTH", 0, all);
            }
        }
        pk = plat_ble_passkey();
        if (pk >= 0 && r <= 4) {                     /* a pad that wants a code typed on it */
            fa_t0(&t);
            fa_ti(&t, pk);
            fa_row(r++, "THE PAD ASKS FOR", t.t, 0, all);
        }
    }
    for (; r <= 4; r++)
        fa_row(r, "", "", 0, all);
    fa_t0(&t);
    if (plat_usb_host_state() == USBH_CONNECTED) {
        const char *nm = plat_usb_host_name();
        fa_ts(&t, nm && nm[0] ? nm : "A PAD");
    } else {
        fa_ts(&t, fa_set.usb_host ? "LOOKING FOR A PAD" : "COMPUTER");
    }
    fa_row(5, "USB PORT (KNOB 1)", t.t, 0, all);
    fa_row(6, "SELECT PICKS, SAVE LINKS", "HOME: BACK", 0, all);
}

/* PAD CHECK (HOME held): what the pad is and what FINGERPAINT made of it, and the last touch's five values as they came
 * in. What to look at together in a playtest: if a value does not move, the pad does not send it */
static void fa_tenths(fa_txt *o, int32_t v)       /* +1.5, -0.3 */
{
    fa_ts(o, v < 0 ? "-" : "+");
    if (v < 0)
        v = -v;
    fa_ti(o, v / 10);
    fa_ts(o, ".");
    fa_ti(o, v % 10);
}
static void fa_check_text(int row, fa_txt *l, fa_txt *r)
{
    static const char *const ANS[4] = {"ASKING", "YES", "YES (API MODE)", "NO ANSWER"};
    const volatile float *tm = fpp_st.tm;
    int32_t v;
    fa_t0(l);
    fa_t0(r);
    switch (row) {
    case 0:
        fa_ts(l, "PAD");
        if (fa_pad_to == TO_BLE_DEV) {
            fa_ts(r, "BT ");
            fa_ts(r, btdev_name());
        } else if (fa_pad_to == TO_USB) {
            const char *nm = plat_usb_host_name();
            fa_ts(r, "USB ");
            fa_ts(r, nm && nm[0] ? nm : "PAD");
        } else {
            fa_ts(r, fa_surf(plat_ms()) ? "MIDI IN (NOT SET UP)" : "NONE LINKED");
        }
        break;
    case 1:
        fa_ts(l, "SET UP BY FINGERPAINT");
        fa_ts(r, fa_pad_to ? ANS[clamp(fpad.answers, 0, 3)] : "-");
        if (fa_pad_to && fpad.answers == FPAD_ASK_NOT_YET) {
            fa_ts(r, " ");
            fa_ti(r, (int32_t)fpad.sent_n);
        }
        break;
    case 2:
        fa_ts(l, "MODE");
        v = fpad.got[FPAD_MPE];
        fa_ts(r, v == 1 ? "MPE" : v == 2 ? "ONE CHANNEL" : "?");
        if (fpad.got[FPAD_BEND] != FPAD_UNKNOWN) {
            fa_ts(r, ", BEND ");
            fa_ti(r, fpad.got[FPAD_BEND]);
        }
        break;
    case 3:
        fa_ts(l, "GRID, SLIDE");
        v = fpad.got[FPAD_GRID];
        if (v >= 1 && v <= 5) {
            fa_ti(r, v);
            fa_ts(r, "X");
            fa_ti(r, v);
        } else {
            fa_ts(r, "?");
        }
        v = fpad.got[FPAD_SLIDE_MODE];
        fa_ts(r, v == 2 || v == 1 ? ", FROM THE TOUCH" : v == 0 ? ", WHERE IT IS" : "");
        break;
    case 4:
        fa_ts(l, "STRIKE, PRESS");
        fa_ti(r, (int32_t)(tm[TM_STRIKE] * 127.0f + 0.5f));
        fa_ts(r, "   ");
        fa_ti(r, (int32_t)(tm[TM_PRESS] * 127.0f + 0.5f));
        break;
    case 5:
        fa_ts(l, "GLIDE, SLIDE, LIFT");
        fa_tenths(r, (int32_t)(tm[TM_GLIDE] * 10.0f + (tm[TM_GLIDE] < 0 ? -0.5f : 0.5f)));
        fa_ts(r, "   ");
        fa_tsigned(r, (int32_t)(tm[TM_SLIDE] * 100.0f));
        fa_ts(r, "   ");
        fa_ti(r, (int32_t)(tm[TM_LIFT] * 127.0f + 0.5f));
        break;
    default:
        fa_ts(l, "FINGERS ");
        fa_ti(l, fpp_st.fingers);
        fa_ts(l, ", SIDE BUTTON ");
        fa_ti(l, (int32_t)fpad.side_n);
        fa_ts(r, "HOME: BACK");
        break;
    }
}
static void fa_draw_check(int all)
{
    int i;
    for (i = 0; i < FA_ROWS; i++) {
        fa_txt l, r;
        fa_check_text(i, &l, &r);
        fa_row(i, l.t, r.t, 0, all);
    }
}

static void fa_draw(uint32_t now)
{
    int all = fa_ui.all, i;
    fa_ui.all = 0;
    if (all)
        lcd_fill(0, 28, 240, 212, C_BLACK);
    fa_draw_head(now, all);
    if (fa_ui.page == FA_PG_MAIN) {
        if (all || now - fa_ui.pad_t >= 50u) {       /* the picture and the parts: twenty times a second */
            fa_ui.pad_t = now;
            fa_draw_pad(all);
            for (i = 0; i < FP_PARTS; i++)
                fa_draw_tile(i, all);
        }
        fa_draw_knobs(now, all);
    } else if (fa_ui.page == FA_PG_LINK) {
        fa_draw_link(all);
    } else if (fa_ui.page == FA_PG_CHECK) {
        fa_draw_check(all);
    } else {
        fa_draw_setup(all);
    }
    fa_draw_status(now, all);
}

void app_ui_init(void)
{
    fa_tick_on = 0;                      /* (the tick stands down while the keys' readings are set up) */
    touch_on(1);                         /* velocity and pressure: the keys' readings on */
    touch_curve(fa_set.curve);
    touch_sens(fa_set.sens);
    fa_tick_on = 1;
    lcd_fill(0, 0, 240, 240, C_BLACK);
    fa_ui.all = 1;
    if (!fa_ui.started) {                /* once: the pad's link as it was left */
        fa_ui.started = 1;
        if (fa_set.usb_host)
            fa_usb_host(1);
        fa_hunt(plat_ms());
        if (fa_kp.back)
            app_say("LOOPS BACK", "PLAY PLAYS THEM");
    }
}

void app_frame(void)
{
    uint32_t now = plat_ms();
    fa_speaker = (uint8_t)(plat_headphones() == 0);
    fa_input(now);
    fa_link(now);
    fa_pad(now);
    if ((uint8_t)(fa_pad_to != 0u || fa_ui.surf_t != 0u) != fa_here) {   /* a pad came or went: the way to play, SLIDE */
        fa_here = (uint8_t)!fa_here;
        fa_apply();
        fa_ui.all = 1;
    }
    fa_player_says();
    fa_keep_tick(now);
    fa_speak(now);
    if (now - fa_ui.calm_t >= 3000u) {   /* voices shed under load come back when there is room */
        fa_ui.calm_t = now;
        if (fp_voice_limit < FP_VOICES && plat_cpu_pct() < 65u)
            fp_voice_limit = fp_voice_limit + 1;
    }
    fa_draw(now);
}

/* ------------------------------------------------------- the host's checks --- */
#ifdef PLAT_HOST
void app_host_reboot(void)               /* the script's "reboot": what the panel and the screen kept in RAM is forgotten */
{
    memset(&fa_ui, 0, sizeof fa_ui);
    fa_here = 0;
    fa_ui.say_n = fpp_st.say_n;          /* (the player's last word is not news after a power-on) */
    fa_tick_btn = 0;
    memset(fa_pi, 0, sizeof fa_pi);
    fa_dirty = 0;
    fa_gain = 0.0f;
    memset(&fa_kp, 0, sizeof fa_kp);
}

int app_host_cmd(const char *cmd, const char *a, const char *b, const char *c, const char *d)
{
    (void)a; (void)b; (void)c; (void)d;
    if (!strcmp(cmd, "gridon")) {        /* FINGERPAINT GRID running in the linked pad, as if loaded and answering (the
                                            upload itself is fm1/test/gridtest.c's): what FINGERPAINT shows on it */
        fgrid.state = FGRID_ON;
        return 1;
    }
    return 0;
}

int app_expect(const char *what, int *got)
{
    int i = what[0] && what[1] ? what[strlen(what) - 1] - '0' : 0;   /* a name that ends in a part's number, from 0 */
    int v, live = 0, first = -1;                     /* the notes played now (not a loop's), and the first of them */
    if (i < 0 || i >= FP_PARTS)
        i = 0;
    for (v = 0; v < FP_VOICES; v++)
        if (fp_st.v_part[v] >= 0 && !fp_st.v_loop[v]) {
            if (first < 0)
                first = v;
            live++;
        }
    if (!strcmp(what, "live"))
        *got = live;
    else if (!strcmp(what, "vnote"))
        *got = first < 0 ? -1 : fp_st.v_note[first];
    else if (!strcmp(what, "vpart"))
        *got = first < 0 ? -1 : fp_st.v_part[first];
    else if (!strcmp(what, "vpress"))                /* in hundredths */
        *got = first < 0 ? -1 : (int)(fp_st.v_press[first] * 100.0f + 0.5f);
    else if (!strcmp(what, "vslide"))
        *got = first < 0 ? -1 : (int)(fp_st.v_slide[first] * 100.0f);
    else if (!strcmp(what, "vpitch"))                /* in tenths of a semitone */
        *got = first < 0 ? -1 : (int)(fp_st.v_pitch[first] * 10.0f + 0.5f);
    else if (!strcmp(what, "mpe"))
        *got = fa_set.mpe;
    else if (!strcmp(what, "scale"))
        *got = fa_set.scale;
    else if (!strcmp(what, "grid"))
        *got = fa_set.grid;
    else if (!strcmp(what, "gridon"))               /* FINGERPAINT GRID runs in the pad */
        *got = fgrid.state == FGRID_ON;
    else if (!strcmp(what, "gridsent"))             /* screens sent to it */
        *got = (int)fa_grid_n;
    else if (!strcmp(what, "after"))
        *got = fa_set.after;
    else if (!strcmp(what, "ble_off"))
        *got = fa_set.ble_off;
    else if (!strcmp(what, "sel"))
        *got = fp_sel;
    else if (!strcmp(what, "mode"))                 /* the way to play as set (SETUP, ARP) */
        *got = fa_set.mode;
    else if (!strcmp(what, "playmode"))             /* the way to play now (no pad: DUO for one that needs it) */
        *got = fa_mode;
    else if (!strcmp(what, "speaker"))              /* nothing in the jack: one channel out */
        *got = fa_speaker;
    else if (!strcmp(what, "voice"))                /* the speaker's voice runs */
        *got = fa_sv_on;
    else if (!strcmp(what, "here"))                 /* a pad is linked or has played */
        *got = fa_here;
    else if (!strcmp(what, "page"))
        *got = fa_ui.page;
    else if (!strcmp(what, "kpage"))
        *got = fa_set.kpage;
    else if (!strcmp(what, "row"))
        *got = fa_ui.row;
    else if (!strncmp(what, "state", 5))
        *got = fp_st.state[i];
    else if (!strncmp(what, "takes", 5))
        *got = fp_st.takes[i];
    else if (!strncmp(what, "events", 6))
        *got = fp_st.events[i];
    else if (!strncmp(what, "mute", 4))
        *got = fp_prm.part[i].mute;
    else if (!strncmp(what, "sound", 5))
        *got = fa_set.part[i].sound;
    else if (!strncmp(what, "tone", 4))
        *got = fa_set.part[i].tone;
    else if (!strncmp(what, "level", 5))
        *got = fa_set.part[i].level;
    else if (!strncmp(what, "density", 7))
        *got = fa_set.part[i].density;
    else if (!strncmp(what, "porta", 5))
        *got = fa_set.part[i].porta;
    else if (!strncmp(what, "vib", 3))
        *got = fa_set.part[i].vib;
    else if (!strncmp(what, "vdelay", 6))
        *got = fa_set.part[i].vdelay;
    else if (!strncmp(what, "trem", 4))
        *got = fa_set.part[i].trem;
    else if (!strncmp(what, "drift", 5))
        *got = fa_set.part[i].drift;
    else if (!strncmp(what, "rate", 4))
        *got = fa_set.part[i].rate;
    else if (!strncmp(what, "stay", 4))
        *got = fa_set.part[i].stay;
    else if (!strncmp(what, "dice", 4))
        *got = fa_set.part[i].dice;
    else if (!strncmp(what, "field", 5))             /* the notes painted into the part's field */
        *got = fp_st.f_n[i];
    else if (!strncmp(what, "fstep", 5))             /* the step its field is on (-1: it does not play) */
        *got = fp_st.f_step[i];
    else if (!strcmp(what, "fkeys")) {               /* keys lit for a field's notes */
        uint32_t m = fa_ui.field_keys;
        for (*got = 0; m; m &= m - 1u)
            *got += 1;
    } else if (!strcmp(what, "tempo"))
        *got = fa_set.tempo;
    else if (!strcmp(what, "bpm"))
        *got = (int)(fp_st.bpm + 0.5f);
    else if (!strcmp(what, "running"))
        *got = fp_st.running;
    else if (!strcmp(what, "looplen"))
        *got = fp_st.master_len;
    else if (!strcmp(what, "voices"))
        *got = fp_st.voices;
    else if (!strcmp(what, "fxmask"))
        *got = (int)fp_fx_mask;
    else if (!strcmp(what, "latch"))
        *got = (int)fpp_st.fx_latch;
    else if (!strcmp(what, "fingers"))
        *got = fpp_st.fingers;
    else if (!strcmp(what, "shaping"))
        *got = fpp_st.shaping;
    else if (!strcmp(what, "layout"))
        *got = fpp_st.layout;
    else if (!strcmp(what, "bend"))
        *got = fpp_st.bend_st;
    else if (!strcmp(what, "octave"))
        *got = fa_set.octave;
    else if (!strcmp(what, "dirty"))
        *got = fa_dirty;
    else if (!strcmp(what, "depth"))
        *got = fa_set.fx_depth;
    else if (!strcmp(what, "usb_host"))
        *got = fa_set.usb_host;
    else if (!strcmp(what, "hunting"))
        *got = fa_ui.hunt_until != 0u;
    else if (!strcmp(what, "padname"))
        *got = fa_set.pad_name[0] != 0;
    else if (!strcmp(what, "limit"))
        *got = fp_voice_limit;
    else if (!strcmp(what, "midi_n"))
        *got = (int)fpp_st.midi_n;
    else if (!strcmp(what, "surf_n"))
        *got = (int)fpp_st.surf_n;
    else if (!strcmp(what, "evfree"))
        *got = fp_st.ev_free;
    else if (!strcmp(what, "two"))
        *got = fa_two;
    else if (!strcmp(what, "pad_to"))               /* the pad's way in: 8 Bluetooth, 1 USB, 0 none */
        *got = (int)fa_pad_to;
    else if (!strcmp(what, "pad_set"))              /* set up by FINGERPAINT: its channels all fingers */
        *got = (int)fa_pad_set;
    else if (!strcmp(what, "pad_answers"))
        *got = fpad.answers;
    else if (!strcmp(what, "pad_sent"))             /* SysEx messages sent to the pad */
        *got = (int)fpad.sent_n;
    else if (!strcmp(what, "pad_heard"))
        *got = (int)fpad.heard_n;
    else if (!strcmp(what, "pad_side"))
        *got = (int)fpad.side_n;
    else if (!strcmp(what, "pad_done"))             /* every setting sent once since the link */
        *got = fpad.set_done;
    else if (!strcmp(what, "pad_mpe"))
        *got = fpad.got[FPAD_MPE];
    else if (!strcmp(what, "pad_link"))
        *got = fpp_set.pad_link;
    else if (!strcmp(what, "feel"))
        *got = fa_set.feel;
    else if (!strcmp(what, "pad_notes"))
        *got = fa_set.pad_notes;
    else if (!strcmp(what, "grid_oct"))
        *got = fa_set.grid_oct;
    else if (!strcmp(what, "key"))
        *got = fa_set.key;
    else if (!strcmp(what, "kept")) {                /* the bytes of the loops kept (-1: none) */
        const fa_keep_t *h;
        *got = fa_keep_now(&h) ? (int)h->len : -1;
    } else if (!strcmp(what, "keepseq")) {
        const fa_keep_t *h;
        *got = fa_keep_now(&h) ? (int)h->seq : 0;
    } else if (!strcmp(what, "keepsame")) {          /* the loops now, kept, are byte for byte the copy kept (1) */
        const fa_keep_t *h;
        uint8_t buf[256];
        uint32_t off = 0, crc = 0;
        int n, size = fp_keep_size();
        while ((n = fp_keep_read(off, buf, (int)sizeof buf)) > 0) {
            crc = fa_crc(crc, buf, (uint32_t)n);
            off += (uint32_t)n;
        }
        *got = fa_keep_now(&h) && h->len == (uint32_t)size && off == (uint32_t)size && h->crc == crc;
    } else if (!strcmp(what, "keeprc"))
        *got = (int)fa_kp.last;
    else if (!strcmp(what, "back"))
        *got = fa_kp.back;
    else if (!strcmp(what, "cuts"))                  /* canvases asked taller than the canvas is (gfx.c): none */
        *got = (int)cv_cuts;
    else
        return 0;
    return 1;
}
#endif
