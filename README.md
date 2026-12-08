# FINGERPAINT for the M-VAVE FM-1

A synth for your fingers that loops what they do. Play it from the FM-1's keys, or from a ROLI Lightpad Block over
Bluetooth MIDI or USB: every touch is kept with its pressure, slide and glide. Four parts loop, a FIELD of painted
notes plays on in the order you played them, 30 wavetable sounds, 16 punch-in effects, and dice you can keep.

![FINGERPAINT on the FM-1](docs/card.png)

**The manual is [fm1/README.md](fm1/README.md)**: the controls, the Lightpad, the sounds and the effects.

## Install

- On [The Firmware Hub](https://thefirmwarehub.com/): FINGERPAINT's card, **Install**, in Chrome or Edge with the
  FM-1 on USB. Or take the `.fwsc` from this repository's newest release.
- To leave it: install any other firmware the same way (the package carries the update loader), or the hub's
  **Back to the official firmware**.
- It keeps its own song. It does not read other firmwares' projects or samples.

## On the VIBE FM

FINGERPAINT for the VIBE FM, with MPE in, the pads, a paint grid on the stage and DAW sync, is in
[ewlusky/fingerpaint](https://github.com/ewlusky/fingerpaint). No pad? Press PLAY there for a demo.

## This repository

The FM-1 edition's complete source, the same files as in ewlusky/fingerpaint at each release (`fm1/`), so that the
FM-1 card and the VIBE FM entry can each have a repository of their own on the hub.

    sh fm1/build.sh check                                # the bench tests, no FM-1
    sh release.sh 1.3                                    # the .fwsc in fm1/out/, as a release builds it

`release.sh` fetches fm1-base, felucca-bsp, JieLi's toolchain and Python at pinned versions, each checked by hash. A
version tag (`v1.9`) has the hub's shared workflow run it and sign the package (`.github/workflows/release.yml`);
`ci.yml` runs the checks and the same build on every push.

Built with [fm1-base](https://github.com/charlesvestal/fm1-base) by Charles Vestal (MPL-2.0) and felucca-bsp, both
fetched at the commits `fm1/build.sh` pins. The wavetables are made by `fm1/tools/wt_make.py`.

## Licence

MIT, see [LICENSE](LICENSE). fm1-base and felucca-bsp keep their own licences.
