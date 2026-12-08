/* FINGERPAINT for the FM-1 - the engine and the player on the bench: plays a script through fpm_play.c and
 * fpm_engine.c, as the app's audio interrupt does, and writes what came out.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 *   fphost SCRIPT [-o out.wav] [-t trace.txt] [-b BLOCK] [-r RATE] [-q]
 *
 * A script is one command a line ('#' starts a comment):
 *   set NAME VALUE          a setting. A part's, with the part's number 0..3 at its end: sound tone attack release
 *                           space press slide glide level pan porta vib vdelay trem (as the engine takes them: 0..1, pan -1..1), oct, mute,
 *                           density drift (0..1), rate stay (their steps), dice (1..99). The whole instrument's: fx_depth drive echo
 *                           reverb volume after latency tempo. The player's: mode keys_part key_press octave mpe bend
 *                           slide_abs grid key scale grid_oct
 *   key K VEL               the FM-1's key K (0..26) goes down with VEL 1..127; VEL 0: it comes up
 *   kpress K P              a held key leans in, P 0..127
 *   btn NAME 0|1            FX PART1 PART2 PART3 PART4 REC PLAY REDO: down, up
 *   tap NAME                a button down and up (two blocks apart)
 *   sel N                   the part 0..3
 *   midi ST D1 D2           a MIDI message as the pad or a keyboard sends it (numbers, 0x.. for hex)
 *   pad ST D1 D2            the same from the pad FINGERPAINT linked to (the app's BLE or USB pad: every channel a finger)
 *   side                    the pad's side button was pressed (the app sees it in fpm_pad.c)
 *   sustain 0|1             ARP held down, let go
 *   wait X                  let time pass: 250 (milliseconds), 2.5s, 4b (beats at the tempo now), 10k (blocks)
 *   wav FILE | wavstop      what comes out from here on, 16 bits stereo
 *   mark TEXT               a line in the trace
 *   print WHAT              a line in the trace: st (the loops), voices, field N (part N's paint), fx (the effects on,
 *                           and those latched), time, grid N (part N's grid: pads a side, what the pad is asked to
 *                           show, the notes from the bottom left)
 * The trace also has a line for every note that starts: "on FRAME PART NOTE VEL OWN" (OWN: 1.. a touch, L a loop's
 * note, F a field's). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../app/fpm_engine.h"
#include "../app/fpm_play.h"

static FILE *wav, *trace;
static uint32_t frames, wav_frames;
static int block = 256, quiet;
static float rate = 44100.0f;
static uint32_t blk0;                        /* the frame the block being worked out starts at */

void fp_test_note(int part, int note, float vel, uint32_t own, int sub)
{
    if (trace)
        fprintf(trace, "on %u %d %d %.3f %s\n", blk0 + (uint32_t)sub * FP_SUB, part, note, (double)vel,
                own & 0x80000000u ? "L" : own & 0x40000000u ? "F" : "T");
}

static void die(const char *a, const char *b)
{
    fprintf(stderr, "fphost: %s %s\n", a, b ? b : "");
    exit(2);
}

static void wav_head(FILE *f, uint32_t n)
{
    uint32_t v;
    uint16_t s;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); v = 36 + n * 4; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
    v = (uint32_t)(rate + 0.5f); fwrite(&v, 4, 1, f); v *= 4; fwrite(&v, 4, 1, f);
    s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = n * 4; fwrite(&v, 4, 1, f);
}
static void wav_stop(void)
{
    if (!wav)
        return;
    wav_head(wav, wav_frames);
    fclose(wav);
    wav = 0;
}

/* MIDI is read between the player's block and the engine's, as the app does */
static uint8_t mq[256][4];                   /* [3]: 1 = from the linked pad */
static int mqn;
static void run_block(void)
{
    static float l[FP_BLOCK], r[FP_BLOCK];
    blk0 = frames;
    fpp_block(block);
    for (int i = 0; i < mqn; i++)
        if (mq[i][3]) fpp_midi_pad(mq[i][0], mq[i][1], mq[i][2]);
        else fpp_midi(mq[i][0], mq[i][1], mq[i][2]);
    mqn = 0;
    fp_block_begin(block);
    fp_block_voices(0, FP_SPLIT, 0);
    fp_block_voices(FP_SPLIT, FP_VOICES, 1);
    fp_block_end(l, r);
    if (wav) {
        int16_t o[2 * FP_BLOCK];
        for (int i = 0; i < block; i++) {
            float a = l[i] * 32767.0f, b = r[i] * 32767.0f;
            o[2 * i] = (int16_t)(a > 32767 ? 32767 : a < -32767 ? -32767 : a);
            o[2 * i + 1] = (int16_t)(b > 32767 ? 32767 : b < -32767 ? -32767 : b);
        }
        fwrite(o, 4, (size_t)block, wav);
        wav_frames += (uint32_t)block;
    }
    frames += (uint32_t)block;
}

static void wait_for(const char *s)
{
    char *e;
    double v = strtod(s, &e), fr;
    if (*e == 'k')
        fr = v * block;
    else if (*e == 's')
        fr = v * (double)rate;
    else if (*e == 'b')
        fr = v * 60.0 / (double)fp_st.bpm * (double)rate;
    else
        fr = v * 0.001 * (double)rate;
    uint32_t end = frames + (uint32_t)(fr + 0.5);
    while ((int32_t)(end - frames) > 0)
        run_block();
}

static int set_part(const char *n, double v)
{
    size_t len = strlen(n);
    int i = n[len - 1] - '0';
    if (len < 2 || i < 0 || i >= FP_PARTS)
        return 0;
    fp_part_prm *p = &fp_prm.part[i];
#define F(nm, fld) if (!strncmp(n, nm, len - 1) && strlen(nm) == len - 1) { p->fld = (float)v; return 1; }
#define I(nm, fld) if (!strncmp(n, nm, len - 1) && strlen(nm) == len - 1) { p->fld = (int32_t)v; return 1; }
    I("sound", sound) I("oct", oct) I("mute", mute)
    F("tone", tone) F("attack", attack) F("release", release) F("space", space) F("press", press) F("slide", slide)
    F("glide", glide) F("level", level) F("pan", pan)
    F("density", density) F("drift", drift) I("rate", rate) I("stay", stay) I("dice", dice)
    F("porta", porta) F("vib", vib) F("vdelay", vdelay) F("trem", trem)
#undef F
#undef I
    return 0;
}
static void set(const char *n, double v)
{
#define F(nm, var) if (!strcmp(n, nm)) { var = (float)v; return; }
#define I(nm, var) if (!strcmp(n, nm)) { var = (int32_t)v; return; }
    F("fx_depth", fp_prm.fx_depth) F("drive", fp_prm.drive) F("echo", fp_prm.echo) F("reverb", fp_prm.reverb)
    F("volume", fp_prm.volume) I("after", fp_prm.after) I("latency", fp_prm.latency) I("tempo", fp_prm.tempo) I("feel", fp_prm.feel)
    I("mode", fpp_set.mode) I("keys_part", fpp_set.keys_part) I("key_press", fpp_set.key_press)
    I("octave", fpp_set.octave) I("mpe", fpp_set.mpe) I("bend", fpp_set.bend) I("slide_abs", fpp_set.slide_abs)
    I("grid", fpp_set.grid) I("key", fpp_set.key) I("scale", fpp_set.scale) I("grid_oct", fpp_set.grid_oct)
    I("pad_link", fpp_set.pad_link) I("pad_notes", fpp_set.pad_notes) I("slide_rel", fpp_set.slide_rel)
    I("limit", fp_voice_limit)
#undef F
#undef I
    if (!set_part(n, v))
        die("no setting", n);
}

static int button(const char *n)
{
    static const char *const B[PB_COUNT] = {"FX", "PART1", "PART2", "PART3", "PART4", "REC", "PLAY", "REDO"};
    for (int i = 0; i < PB_COUNT; i++)
        if (!strcmp(n, B[i]))
            return i;
    die("no button", n);
    return 0;
}

static void print(const char *what, const char *arg)
{
    if (!trace)
        return;
    if (!strcmp(what, "time")) {
        fprintf(trace, "time %u\n", frames);
    } else if (!strcmp(what, "st")) {
        fprintf(trace, "st %u run %d len %d beats %d bpm %.2f", frames, fp_st.running, fp_st.master_len, fp_st.beats,
                (double)fp_st.bpm);
        for (int i = 0; i < FP_PARTS; i++)
            fprintf(trace, " | %d %d %d %d %d", fp_st.state[i], fp_st.len[i], fp_st.takes[i], fp_st.events[i],
                    fp_prm.part[i].mute);
        fprintf(trace, "\n");
    } else if (!strcmp(what, "voices")) {
        fprintf(trace, "voices %u %d", frames, fp_st.voices);
        for (int i = 0; i < FP_VOICES; i++)
            if (fp_st.v_part[i] >= 0)
                fprintf(trace, " | %d %d %d %.3f %.3f %.3f %.4f", fp_st.v_part[i], fp_st.v_note[i], fp_st.v_loop[i],
                        (double)fp_st.v_pitch[i], (double)fp_st.v_press[i], (double)fp_st.v_slide[i],
                        (double)fp_st.v_amp[i]);
        fprintf(trace, "\n");
    } else if (!strcmp(what, "fx")) {
        fprintf(trace, "fx %u mask %x latch %x\n", frames, (unsigned)fp_fx_mask, (unsigned)fpp_st.fx_latch);
    } else if (!strcmp(what, "field")) {
        int p = arg ? atoi(arg) & 3 : 0;
        fprintf(trace, "field %u %d dice %d step %d n %d", frames, p, fp_st.f_dice[p], fp_st.f_step[p], fp_st.f_n[p]);
        for (int i = 0; i < fp_st.f_n[p]; i++)
            fprintf(trace, " | %d %.3f", fp_st.f_note[p][i], (double)fp_st.f_w[p][i]);
        fprintf(trace, "\n");
    } else if (!strcmp(what, "grid")) {          /* part N's grid as the picture lays it: its notes, row 0 first */
        int p = arg ? atoi(arg) & 3 : 0, g = fpp_grid_n();
        int32_t pg, ph, pk, po;
        fpp_pad_wants(&pg, &ph, &pk, &po);
        fprintf(trace, "grid %u %d %d pad %d %d %d %d |", frames, p, g, (int)pg, (int)ph, (int)pk, (int)po);
        for (int r = 0; r < g; r++)
            for (int c = 0; c < g; c++)
                fprintf(trace, " %d", fpp_grid_note(p, c, r));
        fprintf(trace, "\n");
    } else {
        die("print what?", what);
    }
}

int main(int argc, char **argv)
{
    const char *script = 0, *out = 0, *tr = 0;
    char line[256];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) tr = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) block = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) rate = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else script = argv[i];
    }
    if (!script)
        die("usage: fphost SCRIPT [-o out.wav] [-t trace.txt] [-b BLOCK] [-r RATE] [-q]", 0);
    if (block < FP_SUB || block > FP_BLOCK || block % FP_SUB)
        die("a block is a multiple of 32 frames, at most 256", 0);
    FILE *f = strcmp(script, "-") ? fopen(script, "r") : stdin;
    if (!f)
        die("cannot read", script);
    if (tr && !(trace = fopen(tr, "w")))
        die("cannot write", tr);
    if (out) {
        if (!(wav = fopen(out, "wb")))
            die("cannot write", out);
        wav_head(wav, 0);
    }
    fp_engine_init(rate);
    fpp_set.key_press = 1;
    fpp_set.scale = 7;
    fp_prm.latency = 2 * block;
    fpp_init(rate);
    while (fgets(line, sizeof line, f)) {
        char *a[5] = {0, 0, 0, 0, 0};
        int n = 0;
        char *h = strchr(line, '#');
        if (h)
            *h = 0;
        for (char *t = strtok(line, " \t\r\n"); t && n < 5; t = strtok(0, " \t\r\n"))
            a[n++] = t;
        if (!n)
            continue;
        if (!strcmp(a[0], "set") && n >= 3) set(a[1], atof(a[2]));
        else if (!strcmp(a[0], "key") && n >= 3) fpp_post(PE_KEY, atoi(a[1]), atoi(a[2]));
        else if (!strcmp(a[0], "kpress") && n >= 3) fpp_post(PE_KPRESS, atoi(a[1]), atoi(a[2]));
        else if (!strcmp(a[0], "btn") && n >= 3) fpp_post(PE_BTN, button(a[1]), atoi(a[2]));
        else if (!strcmp(a[0], "tap") && n >= 2) {
            fpp_post(PE_BTN, button(a[1]), 1);
            run_block();
            run_block();
            fpp_post(PE_BTN, button(a[1]), 0);
        }
        else if (!strcmp(a[0], "sel") && n >= 2) fpp_post(PE_SELECT, atoi(a[1]), 0);
        else if (!strcmp(a[0], "side")) fpp_post(PE_SIDE, 0, 0);
        else if (!strcmp(a[0], "sustain") && n >= 2) fpp_post(PE_SUSTAIN, atoi(a[1]), 0);
        else if ((!strcmp(a[0], "midi") || !strcmp(a[0], "pad")) && n >= 4) {
            if (mqn < 256) {
                mq[mqn][3] = a[0][0] == 'p';
                mq[mqn][0] = (uint8_t)strtol(a[1], 0, 0);
                mq[mqn][1] = (uint8_t)strtol(a[2], 0, 0);
                mq[mqn][2] = (uint8_t)strtol(a[3], 0, 0);
                mqn++;
            }
        }
        else if (!strcmp(a[0], "wait") && n >= 2) wait_for(a[1]);
        else if (!strcmp(a[0], "wav") && n >= 2) {
            wav_stop();
            if (!(wav = fopen(a[1], "wb")))
                die("cannot write", a[1]);
            wav_frames = 0;
            wav_head(wav, 0);
        }
        else if (!strcmp(a[0], "wavstop")) wav_stop();
        else if (!strcmp(a[0], "mark")) { if (trace) fprintf(trace, "mark %u %s\n", frames, a[1] ? a[1] : ""); }
        else if (!strcmp(a[0], "print") && n >= 2) print(a[1], a[2]);
        else die("what is", a[0]);
    }
    wav_stop();
    if (trace)
        fclose(trace);
    if (!quiet)
        fprintf(stderr, "fphost: %u frames, %.2f s\n", frames, (double)frames / (double)rate);
    return 0;
}
