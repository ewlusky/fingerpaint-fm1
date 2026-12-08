# dicebox 1.0

One small library of chance for all three firmwares (FINGERPAINT, FMLOOP, PIKOVIBE), on the FM-1 and on the VIBE FM.
Four C99 headers, integers only, no memory of their own, no state to save: every roll is a pure function of
(seed, lane, variation, step), so the same take, the same dice and the same knob give the same music, every time,
on both machines. Turn an amount to 0 and you hear exactly what was played.

| Header | What it is | What it answers |
|---|---|---|
| `db_dice.h` | the dice core (was PIKOVIBE's `pv_dice.h`, unchanged) | a roll, a hit at a probability, a pick by weight, a variation that holds, drift, deja vu |
| `db_ear.h` | EAR: learns from your take | "what would the player play next here?" |
| `db_harm.h` | HARMONY: chords as moves | "where can this chord go and still get home?" |
| `db_form.h` | FORM: when to vary and when to come back | "which variation is this block?" |

## EAR: the take is the model

A variable-order Markov model (orders 0 to 3) read straight from the take: no training, no table, nothing to save.
Ask it for the next event and it finds every place in the take whose last one to three events match what was just
played, and picks among what followed. `freedom` (0 to 65536) is how often it lets go of the longer context; below
full freedom it never lets go of the last note, so every two-note step it plays is one the player played. The caller
can weigh places (`weigh`: the same sixteenth, still in the field, ...), and a place the caller rules out wins over
context; `avoid` makes it look for something other than a given event. It returns a place in the take, so the caller
copies the whole event: note, length, velocity, position.

After François Pachet's Continuator (2003, variable-order Markov continuation of a live player) and Marcus Pearce's
IDyOM (2005, variable-order models of melodic expectation, measured in bits).

Measured on the bench (`test/dbtest.c`, a tune it learns three phrases of and is asked about the fourth):

- it expects the held-out phrase at 0.34 bits a note at freedom 0.3, against 2.36 for a model that only counts notes;
- freedom 0 / 0.25 / 0.5 / 0.75 / 1: two-note steps the player's 100 / 100 / 100 / 100 / 63 %, four-note runs
  100 / 94 / 77 / 55 / 12 %: freedom is a smooth dial from "the take" to "the take's notes in a new order";
- a drum take at freedom 0.5 with a same-sixteenth weigh: the kick stays on the one 92 %, the snare on two and four
  90 %, 13 % of hits change;
- a quarter of the notes given to the ear changes 21 % of the tune; none given changes none.

## HARMONY: Riemann's moves on 24 triads

Triads as numbers (root * 2 + minor). The three neo-Riemannian moves P (parallel), L (leading-tone) and R (relative)
each keep two notes and move one by a step; the compounds PL, LP, PR, RP are the film-score chromatic mediants (C to
Ab, C to E) and LR, RL are a fifth up and down. `harm_walk` makes a progression of n chords, one move at a time,
that leaves home and always ends one move from home (the loop closes), by keeping only moves from which home is still
reachable in the chords left (Pachet and Roy's Markov chains under constraints, done with a breadth-first distance).
Styles weigh the moves: `HARM_GENTLE` stays mostly in the key (90 % of chords in C major from C), `HARM_STRANGE`
leans on the mediants (33 %). Also: scale snapping (`harm_snap`), voice-leading distance (`harm_vl`).

After Hugo Riemann, Richard Cohn (1997, 2012) and Dmitri Tymoczko (2011).

Examples straight from the bench, eight chords from C:
`C Am F Dm Am Em G Em` (gentle), `C Eb Gm Ebm Eb G B Eb` (strange).

## FORM: variation, holds and deja vu

`form_block(cycle, hold)` says which block of `hold` cycles this is; `form_var(lane, block, home, dejavu, ring)`
gives that block a variation number: 0 (the take) on every `home`-th block, otherwise a new one, or with probability
`dejavu` one of the last `ring` heard (the deja vu of Mutable Instruments Marbles, Emilie Gillet).

## Rules for every firmware that uses it

- Amount 0 is the take, note for note (each firmware has a check for it).
- Same seed, same take, same amounts: same music (each firmware has a check for it).
- Randomness is easy to clear: one control sets every amount to 0.
- Cost: a pick reads the take at most twice (two passes over its places); no memory is taken.

## Copies

dicebox lives here, in ewlusky/fingerpaint `dicebox/`. Each firmware carries a flat copy of the four headers next to
its code, with `dicebox.sums` and a `dicebox-check.sh` that fails if a copy was edited where it was put.

```sh
sh dicebox/test.sh                 # the bench: 26 checks; `sh dicebox/test.sh sums` rewrites dicebox.sums
sh dicebox/vendor.sh fm1/app       # copy into a firmware folder (also ../megamloop/fmloop/app, ../pikovibe/fm1/app)
sh dicebox/check.sh fm1/app        # here: is the copy the library?
sh fm1/app/dicebox-check.sh        # anywhere: are the copies intact?
```

Change it here, run the bench, vendor it again everywhere; never edit a copy.

| Firmware | Uses |
|---|---|
| FINGERPAINT 1.2 (FM-1 and Vibe) | dice; EAR in FIELD: the field learns the order you paint notes in and plays lines in your order |
| FMLOOP 1.7 / VIBE 2.3.0 (planned) | dice; EAR for IMPROVISE per part; HARMONY for WANDER progressions; FORM for holds and returns |
| PIKOVIBE | dice (its `pv_dice.h` is `db_dice.h`) |

MIT, (c) 2026 Evan (ewlusky).
