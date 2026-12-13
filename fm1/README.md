# FINGERPAINT, FM-1 edition

FINGERPAINT as a firmware of its own for the M-VAVE FM-1: the MPE synth and loop pedal runs inside the FM-1, with no
computer and no VIBE FM. An MPE pad links to the FM-1 by Bluetooth MIDI or on its USB port, the FM-1's keys play too,
and the two can share the work in five ways. It is a separate build from the FINGERPAINT Vibe in this repository: the
same sounds and the same rules for the loops, cut to the FM-1's memory (8 voices at once instead of 20), and since 1.0
with things of its own: ten sounds that live under the finger, and dice that play a part on for you ("The dice");
since 1.1 the glide and late vibrato of a chip-game lead (MOTION); since 1.2 a field that listens to the order you
play in; since 1.3 it takes charge of a ROLI Lightpad ("New in 1.3"); since 1.4 it keeps your loops and has a voice
for the FM-1's own speaker ("New in 1.4").

![FINGERPAINT on the FM-1's screen: two parts loop, two fingers play a third, an effect is held](docs/screen.png)

**Status: 1.4 is the release, installed on a real FM-1** (13 December 2026, in from FMLOOP 2.1: it starts and runs
with no crash recorded). Its kept loops were tried there on 10 December: SAVE held, the FM-1 restarted, and the same
loop came back. Eight held notes on each of the seven heaviest sounds kept all eight voices there (10 December, before
the speaker's voice). 1.3 installs from and back to the other firmwares and M-VAVE's own, and 1.2 was played there for
14 minutes on 7 December: a loop records and plays, an effect punches in, no crash, no dropouts. The speaker's new
voice has not yet been heard on the FM-1. Its sound engine and player are also tested on a bench (`fm1/test/check.py`:
207 checks listen to what they play), the whole firmware in fm1-base's host simulator (thirteen scripts press the
buttons and keys and send the pad's MIDI, with a picture of the screen at every step), and its package is built on
GitHub. Three things are still to try with the Lightpad on the hardware: whether the pad pairs over Bluetooth, whether
it shows up on the USB port behind a powered hub, and FINGERPAINT's own program on the pad. Installing any firmware on
an FM-1 is at your own risk; the way back is under "Getting back".

It was written around the **ROLI Lightpad Block M**: the picture on the screen follows the pad's own 5 x 5 grid and its
small 4 x 4, 2 x 2 and one-pad grids. Any MPE controller works, and so does a plain MIDI keyboard.

## New in 1.4

**Your loops survive a power-off.** Hold **SAVE** (more than half a second): every part's loops, with all their
layers, are kept on the FM-1 together with the settings, and at the next power-on they are back, stopped, until PLAY
plays them. The loops pause for the moment it takes and play on. Two copies are kept, so switching off in the middle
of a save leaves the loops kept before. A tap of SAVE keeps the settings alone, as before; holding SAVE with nothing
recorded forgets the kept loops. The fields are not kept (they are played again from the dice). FMLOOP's saved song
lives elsewhere in the flash, so an FM-1 that has both keeps both. PIKOVIBE's sounds fill that part of the flash:
installing PIKOVIBE wipes the kept loops (as it does FMLOOP's song).

**With no pad linked, the keys get what they can use.** ARP steps between the two ways to play the keys manage
alone, DUO and FIELD. A way that needs the pad (PAINT, SHAPE, SHAPE FX) can still be picked in SETUP: it says
NEEDS A PAD and DUO plays until a pad links or plays, then it is back. SLIDE (PLAY's knob 4) is the slide itself
from the middle, left darker, right brighter, because the keys cannot slide; with a pad it is again how much a
finger's slide does. BEND (SOUND's knob 3) is the reach of a finger's glide, so it is greyed until a pad is there.

**The built-in speaker gets everything.** It plays the left channel only (measured on Evan's FM-1), so with nothing
in the headphone jack the FM-1 sends one channel, the same on both sides: what is panned right, and the echo's right
repeats, are heard too. Headphones in: stereo again. A computer recording over USB with nothing in the jack gets that
one channel as well.

**A voice for the speaker.** With nothing in the jack (and no computer recording over USB) the sound is made for the
speaker, as PIKOVIBE's is: what it cannot play (under about 270 Hz) is left out instead of using up the headroom, half
of its bump at 590 Hz is evened out, and it plays 7 dB louder, with a limiter that acts only near the top of MASTER.
Headphones and USB recordings get the sound as before.

**The newest fm1-base** (13 Dec): a last note-off or Stop coming in through the TRS MIDI jack is no longer lost (a hung
note), and two different firmwares installed one after the other without switching off no longer risk the FM-1
starting in its update mode.

**BOWED and DRONE as loud as the other held sounds.** They were about 5.5 LU louder than every other held sound, so a
chord of them pressed the output's ceiling (measured on Evan's FM-1: eight notes sat flat on the ceiling). Now BOWED
is about 2 LU over the middle of the sounds and DRONE about 1, and an eight-note chord of either has the headroom
the other pads have. (The VIBE edition's two get the same change.)

**The kits balanced.** Every drum was measured on a loudness meter, in all three kits: the CRASH was about 8 LU
louder than the KICK, the SNARE 5 and the CLAP 8 quieter, the toms as loud as the kick. Each drum now has its place
in the kit, as a drum machine's mix: KICK, then SNARE, CLAP and the toms a little under it, the CRASH, CONGA and OPEN
HAT further down, RIM and COWBELL lower, the hats and SHAKER lowest. (The VIBE edition's kits get the same.)

**The Lightpad's colours follow KEY and SCALE.** A KEY or SCALE change recoloured nothing until something else
changed (the part, the sound, the grid); now the pads change colour where they are as soon as the notes under them do.

**The chip's load moved to SETUP** (the bottom line of the main page shows the pad's link only, and MAX 6 when the
chip ran out of time and plays fewer voices). A screen reader hears the load too, on SETUP.

Every knob does something on every sound now. A knob audit (each knob at 0 against 1) found some that did next to
nothing. In the middle, where they start, nothing sounds different.

- **SPACE** past the middle also gives the dry basses and the kits an echo and a room of their own.
- **ATTACK** on a kit: left of the middle a harder hit (a click, a deeper pitch drop), right of it a softer one (it
  fades in, up to 40 ms). On every other sound ATTACK's right half now reaches at least 150 ms.
- **DEPTH** in REPEAT 1, 1/2 and 1/4, REVERSE, HALF, DOUBLE and FREEZE: left of the middle
  the effect is blended with what plays. Right of the middle the effect is pushed: repeats, REVERSE and HALF go lower,
  DOUBLE higher, and FREEZE sinks what plays under the frozen room. PUMP: left a light, quick dip, right the full pump.
  Pressing on an effect's key keeps repeats, REVERSE, HALF and DOUBLE in tune; a firm press takes them a whole octave.
- **REVERB** is the room's size as well as its level: left a smaller room, right a bigger one with a longer tail.
- The room's eight lines are laid out to fit their memory at any sample rate (the VIBE edition found a host rate
  where they did not). At the FM-1's own 44.1 kHz nothing changes.

- **The Lightpad runs FINGERPAINT's own program** (FINGERPAINT GRID, `pad/`), loaded into its memory every time it
  links, the way ROLI's NOISE app drove it: never saved as the pad's default and never its firmware, so unplugged it is
  ROLI's own again. Every part has its own screen: a kit's pads each a colour, a melodic part in a two-colour gradient
  by note with the root white and the notes outside the scale dim, as NOISE colours them. A new part sweeps across the
  pad. The lightest tap plays (at about a quarter, as NOISE) and glows; light touches count for more. The side button
  is FINGERPAINT's: a quick press is the next part, as before; held, the pad is the sixteen effects (a square each,
  harder = deeper) while what you play rings on, and letting go plays again. A pad that will not take the program
  works as in 1.3.

What Evan's playtests with the Lightpad turn up goes into the next version.

## New in 1.3: the Lightpad overhaul

After the first playtest with a real Lightpad (8 December 2026), FINGERPAINT stops hoping the pad is set right and
sets it up itself:

- **Every time the pad links** (Bluetooth or the USB port), FINGERPAINT sends it its settings in ROLI's own SysEx: MPE
  on channels 2 to 16, a bend range of 48, slide measured from where the finger lands, its sensitivities (SETUP: PAD
  FEEL), and FINGERPAINT's key, scale, octave and grid. It reads back what the pad has. The pad's own lights then show
  FINGERPAINT's key and scale, and change when you change them on the FM-1. A pad left in single-channel mode by
  another app still glides, presses and slides.
- **Light touches are heard**: the lightest strike is at most 12 dB under the hardest (it was 23). **Leaning in
  swells** a note by 9 dB or more on every melodic sound, and a held note you do not lean on settles lower so the
  swell has room. Pressure bows every string sound, like an e-bow. **Slide over one pad** brightens a sound by an
  octave or moves its wave. **Glide** is a semitone a pad. A slow **lift** rings, a fast one is short; a drum held and
  flicked off is choked.
- **The grid is the part's own**: the kit part is the pad's 4 x 4 with the kick in the bottom left, the others the 5 x
  5 from the key's C3 (SETUP: PAD NOTES lays out the scale's notes only). The picture and the pad always agree.
- **The pad's side button** goes to the next part, as in NOISE: the pad changes grid and the screen follows.
- **HOME held** opens PAD CHECK: the pad, whether FINGERPAINT set it up, its mode, grid and slide, and the last touch's
  strike, press, glide, slide and lift as they came in. If a value does not move, the pad does not send it.
- **ARP held** is a sustain pedal: what you let go of rings on until ARP comes up (a tap still changes the way to
  play). **OCT- / OCT+** move the pad's grid with the keys; **FX + OCT** moves the key a semitone (the pad relights);
  both OCT at once go back to the middle.
- **Effects are heard at once**: each starts at the FX page's DEPTH, and pressing harder on its key takes it deeper.
  PUMP and ECHO go deeper than before.

Still to come (1.4): the pad lit in each part's colour by a small program of FINGERPAINT's own on the pad, the side
button's double tap and held control page, and knobs that change only the notes your fingers hold.

## Linking the pad

Three ways, the first one with no cable at all:

1. **Bluetooth MIDI.** Switch the pad on, with nothing else connected to it. On the FM-1 press **GLO** (the PAD LINK
   page): the pad appears in the list. **SELECT** picks it, **SAVE** links it. The FM-1 remembers the pad and looks
   for it by itself for a minute at every power-on and after the link is lost (SETUP: AUTO LINK). **SAVE** on the
   linked pad lets it go.
2. **USB, behind a powered hub.** On the PAD LINK page turn **KNOB 1** to the right: the USB port becomes a host
   (USB PORT: A PAD). The FM-1 gives the port no power, so the pad needs a powered hub or a powered adapter between
   them. While the port hosts a pad the FM-1 is not a USB device: no computer sees it, and nothing can be installed
   over USB until the knob is turned back to COMPUTER. Press **SAVE** on the main page to keep the choice.
3. **Through a computer.** Plug both into a computer and route the pad's MIDI output to the FM-1's USB MIDI input
   ("FINGERPAINT FM-1"), all sixteen channels, in any MIDI router or DAW.

Nothing has to be set on a ROLI Lightpad: FINGERPAINT sets it up when it links (MPE on channels 2 to 16, a bend range of
48, slide from the touch, its key, scale and grid) and checks what the pad has (HOME held: PAD CHECK). For another pad
or a keyboard, MIDI channel 1 is taken for a keyboard and 2 to 16 are fingers. SETUP changes that (MPE: AUTO, EVERY
CHANNEL, OFF; BEND RANGE), and with a Lightpad linked those settings go to the pad too.

## The first minute

1. **Touch the pad.** Part 1 plays GLASS KEYS. Press harder, glide sideways, slide up and down: the dot on the
   picture grows, moves and gets its spark.
2. **REC**, play a phrase, **REC** again. That is the first loop. It sets the length and the tempo.
3. **ENV** is part 2 (SUB PRESS, a bass: pressure opens it), **LFO** part 3 (SAW HERO, a lead), **EDIT** part 4
   (KIT 808: the pad's bottom left square is the kick). **REC** on each gives it a loop. **PRESETS** changes the
   selected part's sound (thirty of them: "The sounds").
4. **REC** on a part that plays adds a **layer**. Hold REC a second to take the last layer off; **SEQ** brings it
   back.
5. **Hold FX and press a white key** to punch an effect in. Let go and it snaps back. A double tap latches it.
6. **ARP** changes who plays what: see "Five ways to play".
7. **ARP until the screen says FIELD**, then play three or four notes and take your hands away: the part goes on
   playing them by itself. That is the dice: see "The dice".

## Five ways to play

| | The pad | The FM-1's keys |
| --- | --- | --- |
| **DUO** | plays the selected part | play it too (SETUP: KEYS PLAY can give them a part of their own) |
| **PAINT** | plays the selected part | are the loop pedal (black keys) and the sixteen effects (white keys) |
| **SHAPE** | one finger presses, bends and brightens the notes of the keys | play the notes |
| **SHAPE FX** | its squares punch the sixteen effects in, pressure being how deep | play the notes |
| **FIELD** | plays the selected part, and paints what it plays into the part's field | play and paint too |

## The dice

Three things play by dice, and all three are worked out from a number, never drawn: the same number gives the same
music every time, so nothing is lost by trying, and everything can be put back.

**The knobs' DICE page** (a click of ALGORITHM to the left of PLAY, or HOME five times) belongs to the selected part:

- **DENSITY** is how much of the part plays. At 100 a loop plays every note as it was recorded. Turned down, its soft
  notes drop out first, the same ones every time round, and every lower setting is a thinning of the one above it:
  turn it back up and they are all there again. A layer recorded while DENSITY is down plays back as it was heard.
- **DRIFT** is how far the part wanders. At 0 nothing does: every round is the same. Turned up, a share of the notes
  takes new dice from time to time (other notes drop out, strikes change), and a loop's or a field's notes are pressed
  and slid a little as if a hand were on them. A change is heard again before the next one comes, so it sounds meant:
  four times at low settings, twice in the middle; from about 70 up every round is new. Back at 0 it is the part as
  it was.
- **RATE** and **STAY BARS** are the field's (below).

**The dice number.** Every part has one, 1 to 99: hold **FX** and turn **SELECT**. Another number is another way
through the same loop or the same paint; the old number is the old way again. The DICE page shows it at the foot of
the screen.

**FIELD** (the fifth way to play, on ARP). What you play on the pad or the keys still sounds, and is also painted into
the selected part's field: up to twelve notes, each as heavy as it was struck, and heavier the longer it is held or
leaned on. The field plays on by itself, a step at a time:

- **RATE** is the step: 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32.
- **DENSITY** is the share of the steps that sound, to the note. The first beat of a bar is the last to go, then the
  other beats, then the eighths between them.
- Which note a step plays: the field listens to how you played. Notes played one after another are a line, and the
  field goes on from the notes it has just played the way you went on from them. It joins your steps in new ways
  rather than playing your line back, and the more of a line you play into it, the more it follows you. Notes struck
  together are a chord with no order: from those it picks by weight, the notes you leaned on coming up most. A note
  you played on a beat comes back on beats more than between them. About one note in five is tied into the next.
- The phrase repeats exactly. It is two bars long before there is a loop, and as long as the first loop after (a
  loop shorter than two bars counts twice or four times). DRIFT lets it change; the dice number picks another phrase.
- **STAY BARS** is how long paint lasts: 1, 2, 4, 8 or 16 bars, or ALWAYS. As a note fades it is played softer and
  less often, so the field follows your hands: play a new chord and the old one thins out. Its notes are framed on the
  pad's picture and lit on the keys.

The field plays in every way to play once it is painted, so you can paint, press ARP, and play over it. A muted part's
field is quiet. Before there is a loop it goes by SETUP's TEMPO; after, by the loops' clock, and PLAY stops and starts
it with them.

**REC writes the field down.** A layer recorded on a part while its field plays gets the field's notes exactly as they
were heard, beside whatever you play yourself, and the field is spent: the loop plays on in its place, and DENSITY and
DRIFT go on working on it. A first loop recorded over a field is cut to whole bars (1, 2, 4 or 8) of its tempo.

**To get rid of it:** **FX + REC** takes the selected part's field and leaves its loop; FX + REC again empties the
part. DRIFT to 0 stops the wandering, DENSITY to 100 brings every note back.

## The sounds

PRESETS turns through thirty, in five groups. Twenty are the Vibe's; the ten in bold are the FM-1 edition's own.

| Group | |
| --- | --- |
| KEYS | GLASS KEYS, NYLON, MALLETS, SQUEEZEBOX, **DRAWBARS**, **CHIP KEYS**, **GLASS HARP** |
| BASS | SUB PRESS, ACID SLIDE, FM BASS, RUBBER BASS, **GROWL BASS** |
| LEAD | SAW HERO, PULSE HERO, BREATH, BOWED, **SYNC HERO**, **SWARM**, **CHAOS** |
| PAD | SWELL PAD, TAPE STRINGS, CHOIR GLASS, SHIMMER, DRONE, **VOWELS**, **HIVE**, **EMBERS** |
| DRUMS | KIT 808, KIT TIGHT, KIT GLITCH |

- **Six wavetable sounds** (DRAWBARS, CHIP KEYS, GLASS HARP, GROWL BASS, SYNC HERO, VOWELS): each is a row of eight
  waves, and the finger moves through the row. PRESS and SLIDE morph the wave: more drawbars, a wider pulse, a harder
  sync sweep, another vowel.
- **SWARM and HIVE** are five sawtooths that pull on each other. Left alone they drift apart into a wide chorus;
  PRESS pulls them into one hard voice, SLIDE up spreads them out of each other's reach, SLIDE down locks them.
  HIVE is the slow, wide one.
- **CHAOS and EMBERS** have no fixed wave at all: twelve points that wander a little every time they come round.
  PRESS makes the wave rougher and brighter, SLIDE lets its pitch waver. EMBERS is the soft one.

The tables are computed from sums of harmonics by `fm1/tools/wt_make.py`; nothing is sampled.

## The panel

| | |
| --- | --- |
| Keys | Play the selected part (a kit: the lowest key is its first drum). The twenty from F3 to C5 feel velocity and pressure: leaning on a held key presses harder. The seven of the top row (C#5 to G5) feel velocity only. |
| OCT-, OCT+ | The keys an octave down or up, and the Lightpad's grid with them. **FX + OCT**: the key a semitone down or up. Both at once: back to the middle. |
| SEL, ENV, LFO, EDIT | Parts 1 to 4. With **FX** held: mute the part, or bring it back. |
| REC | The selected part's loop button. Empty: record, and REC again closes the loop. Playing: a new layer, and REC again lays it. Held a second: the last layer comes off. **FX + REC**: the part's field is gone, or, when it has none, the part is empty again. |
| PLAY | Every loop from its top, or stop. **FX + PLAY**, twice: every part is empty again. |
| SEQ | The layer taken off comes back. |
| FX held | The keys are the loop pedal and the effects, as in PAINT (below): an effect starts at the FX page's DEPTH, and pressing harder on its key takes it deeper. Tapped alone: the latched effects let go. |
| ARP | Tapped: the way to play, DUO, PAINT, SHAPE, SHAPE FX, FIELD (no pad linked: DUO and FIELD). Held: sustain, what you let go of rings on until ARP comes up. |
| SELECT | The part. With **FX** held: the selected part's dice number. On a list page: the row. |
| PRESETS | The selected part's sound. |
| KNOB 1 to 4 | The four values at the foot of the screen. **HOME** or **ALGORITHM** turns to the next page of them. |
| HOME held | PAD CHECK: what the pad is, how it is set up, and the last touch's five values. HOME again: back. |
| The pad's side button | The next part (a Lightpad set up by FINGERPAINT). |
| GLO | PAD LINK, then SETUP, then back. **HOME** goes back at once. |
| SAVE | Tapped: keeps the settings (it is lit while something has changed). Held: keeps the loops too, through a power-off (1.4). On PAD LINK: links the picked pad, or lets the linked one go. |
| MASTER | The volume. |

The knobs' pages:

| Page | KNOB 1 | KNOB 2 | KNOB 3 | KNOB 4 |
| --- | --- | --- | --- | --- |
| PLAY (the selected part) | TONE | SPACE (its share of echo and reverb) | PRESS (how much pressure does) | SLIDE (how much slide does) |
| SOUND (the selected part) | ATTACK | RELEASE | BEND (how far a finger's sideways glide bends) | PAN |
| MOTION (the selected part) | GLIDE (notes slide into each other, OFF to 600 ms) | VIBRATO (a late one, up to a semitone) | DELAY (until the vibrato and tremolo come, 0 to 1.2 s) | TREMOLO (its depth) |
| MIX | PART 1 (its level) | PART 2 | PART 3 | PART 4 |
| FX | DEPTH (of the punch-in effects) | ECHO | REVERB | DRIVE |
| DICE (the selected part) | DENSITY (how much of it plays) | DRIFT (how far it wanders) | RATE (its field's step) | STAY BARS (how long paint lasts) |

**MOTION** is the chip-game lead: turn GLIDE up and every note of the part slides in from the one before it, in the
time it shows, a chord's notes all from the same place (even played a while later, and on loops and fields too). Turn
VIBRATO up and a held note wobbles in pitch, but only after DELAY, faded in over a quarter of a second; TREMOLO does the
same to its level, in step with the vibrato. Every new note starts clean and waits again. At GLIDE OFF, VIBRATO 0 and
TREMOLO 0 a part sounds as its sound was made (a sound's own glide and vibrato stay; these add to them). Try SAW HERO
or PULSE HERO with GLIDE 40 ms, VIBRATO 30, DELAY 300 ms.

The keys as the loop pedal (PAINT, or while FX is held):

- **The sixteen white keys**, left to right, are the effects: REPEAT 1, REPEAT 1/2, REPEAT 1/4, RISE, REVERSE,
  TAPE STOP, HALF, DOUBLE, WOBBLE, CRUSH, LOWPASS, HIPASS, GATE, PUMP, ECHO, FREEZE. Held: on. A double tap: latched,
  and another double tap lets it go.
- **The eleven black keys**, left to right: the loop buttons of parts 1 to 4 (each works as REC does), the mutes of
  parts 1 to 4, take a layer off, bring it back, play or stop.

The lights follow: a part's button is lit when it is selected, REC while a take runs, PLAY while the loops run, SAVE
while a change is unsaved. On the keys as a pedal, an effect that is on, a loop that plays (blinking while it records)
and a muted part are lit. On the keys as keys, the notes of the field of the part they play are lit.

## The screen

The pad's picture is on the left: its grid with the scale lit (a kit: its sixteen drums; SHAPE FX: the effects), a
dot for every note that sounds, as big as it is pressed, moved by its glide, in its part's colour, and the paint it
leaves; a frame round every note of a field, as bright as the note is heavy. The four parts are beside it: sound,
what the part does (EMPTY, REC, LOOP x3, LAYER 4, FIELD, LOOP + FIELD, MUTED), where the loop or the field's phrase
is, how loud the part is. Under them the four knobs, then two lines: the effects that are on, the tempo and the
keys' octave; the pad's link (on SETUP also how much of the chip's time the sound takes). When the chip runs out of
time the firmware plays fewer voices at once (MAX 6) and gives them back when there is room.

A screen reader ([fm1-reader](https://github.com/charlesvestal/fm1-reader)) hears the pages, the knobs and the
messages.

## SETUP

GLO twice. SELECT picks a row, KNOB 1 changes it, SAVE keeps it.

| Row | |
| --- | --- |
| WAY TO PLAY | as ARP |
| KEYS PLAY | THE SELECTED PART, or always PART 1 to 4 |
| KEY PRESSURE | OFF: a key plays as hard as it was struck, and stays there |
| AFTER THE FIRST PASS | PLAY, or NEXT LAYER: the take goes straight on into a second layer |
| TEMPO BEFORE A LOOP | 75 to 148: what a field goes by until a first loop sets the tempo |
| MPE | AUTO (channel 1 a keyboard, 2 to 16 the pad), EVERY CHANNEL (channel 1 a finger too), OFF (all a keyboard) |
| BEND RANGE | AUTO (48, or what the pad says), 2, 12, 24, 48, 96 semitones |
| SLIDE | FROM THE TOUCH (where the finger landed), or FROM THE MIDDLE of the pad |
| PAD GRID | AS THE PAD (a Lightpad set up by FINGERPAINT: the part's own grid, the kit 4 x 4 and the rest 5 x 5; another pad: the picture follows what it plays), or one of the five grids set by hand (a Lightpad is set to it) |
| KEY, SCALE, GRID OCTAVE | the scale the 5 x 5 grid is laid out in; a linked Lightpad is set to them and lights them |
| PAD FEEL | SOFT, MEDIUM, FIRM: how hard the pad has to be played (FINGERPAINT's strike curve and the pad's own sensitivities) |
| PAD NOTES | ALL, SCALE LIT (every note, the scale's lit, as the pad comes), or SCALE ONLY (the pad's hide mode) |
| KEY VELOCITY, KEY PRESSURE FEEL | how the FM-1's own keys answer, -5 to +5 |
| BLUETOOTH | OFF switches the radio off |
| AUTO LINK | the pad linked last is looked for at power-on |
| USB PORT | COMPUTER, or A PAD (a host: see "Linking the pad") |
| VERSION | |

## Install

The package is `fingerpaint-fm1-<version>.fwsc`, built by this repository's `fm1-build` workflow (its run's
artifact, and a release once there is one). It installs like any FM-1 firmware: with a web installer for `.fwsc`
files in Chrome or Edge, or with M-VAVE's own updater. Its identity is `FM-1_953`.

## Getting back

- Any other firmware installs over FINGERPAINT the same way: the updater is fm1-base's and answers while FINGERPAINT
  runs, as long as the USB port is the computer's (PAD LINK, KNOB 1 to the left).
- If the FM-1 does not start twice in a row it comes up in **SAFE MODE**: no sound, only the updater. Install any
  firmware from there.
- **REC held at power-on** is the chip's own update mode, whatever the firmware does.

## Build

`fm1/build.sh check` builds the sound engine and the player for the bench (`fm1/test/fphost.c`: a C compiler and
Python 3 with numpy, nothing else) and runs `fm1/test/check.py`, which plays scripts through them and listens.

`fm1/build.sh host` builds the app for fm1-base's host simulator (a C compiler, Python 3 with Pillow) and runs the
scripts in `fm1/app/tests/`: the log, the screenshots and the recordings land in `fm1/out/host/`. The last picture of
`5_card.txt` is `fm1/docs/screen.png`, the picture above.

`fm1/build.sh` builds the package, `fm1/out/fingerpaint-fm1-<version>.fwsc`. It fetches fm1-base at a pinned commit
(and the felucca-bsp commit fm1-base pins) into `fm1/work/` and runs fm1-base's own build, which needs JieLi's Linux
toolchain and three files of JieLi's AC79 SDK: fm1-base's `tools/setup_toolchain.sh` fetches them, each checked
against a pinned hash. `.github/workflows/fm1-build.yml` does all of it on GitHub on every push that touches `fm1/`.

The sources: `fm1/app/fpm_engine.c` (the sound engine: voices, loops, fields, effects; floats only, no maths
library), `fpm_play.c` (the player: what a finger, a key and a loop button mean in each way to play) and `app.c` (the
panel, the screen, the pad's link). The first two know no hardware and build anywhere. `db_*.h` are dicebox, the
generative library the three firmwares share (its source and its bench are in `dicebox/` at the top of this
repository; these are copies that `dicebox/check.sh` holds to it): `db_dice.h` the dice (a roll is a pure function of
a seed and of where it is asked, with no state), `db_ear.h` the ear the field listens with. `fpm_wt.h` is the wavetables, written by `fm1/tools/wt_make.py`.

## Licence and credits

FINGERPAINT's files are MIT (see [LICENSE](../LICENSE)), copyright Evan (ewlusky). The firmware is built on
[fm1-base](https://github.com/charlesvestal/fm1-base) by Charles Vestal and
[felucca-bsp](https://github.com/hugelton/felucca-bsp) by Leo Kuroshita (both MPL-2.0), with fm1-base's own Bluetooth
stack by Henri David (used under MPL-2.0); a package also carries JieLi's boot files, as every FM-1 firmware does. All sounds are synthesized by the
firmware. No samples ship with it.

The dice owe their ideas to others, and none of their code: sawtooths coupled as Kuramoto's oscillators are in Vald
Labs' Kurare; the wave that wanders is Iannis Xenakis' dynamic stochastic synthesis (GENDYN); a change that repeats
before the next one comes is "legitimising" in Mr-Roboto's fm1-tangram; a density knob that thins and restores, and
chance by step, are in the OXI One and Squarp's Hapax.

ROLI and Lightpad are trademarks of their owner, M-VAVE and FM-1 of theirs; this project is not affiliated with or
endorsed by either.
