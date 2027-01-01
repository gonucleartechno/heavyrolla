# HEAVY ROLLA

**Drive your futuristic battle-tank over a landscape of breakbeats, on the M-VAVE FM-1.**

<img src="docs/card.png" width="480" alt="The HEAVY ROLLA logo over a wireframe landscape, with the tank driving toward the hills">

Every hill is a different break: 180 of them, 40 with names and a spinning diamond on top. Park on a hill to loop its beat. Roll between hills and each 16th is chopped from the beats around you. Then smash the keys for FX.

**[Play it in your browser](https://gonucleartechno.github.io/heavyrolla/play/)** · **[Get the beats and the cheat sheet](https://gonucleartechno.github.io/heavyrolla/)** · [Video](https://gonucleartechno.github.io/heavyrolla/heavyrolla.mp4) · [Releases](https://github.com/gonucleartechno/heavyrolla/releases)

## Install

> **Back up first.** The beats fill the FM-1's whole user storage. Loading them erases projects, samples and voices saved by the stock or any other firmware.

1. Install the `.fwsc` from [Releases](https://github.com/gonucleartechno/heavyrolla/releases) with [The Firmware Hub](https://thefirmwarehub.com/) or M-VAVE's updater.
2. Open the [HEAVY ROLLA page](https://gonucleartechno.github.io/heavyrolla/) in Chrome or Edge with the FM-1 on USB, and press **Load the beats**. It takes about a minute, and you only do it once.
3. Press **PLAY**.

To leave, install any other firmware the same way, or go back to the original V15 from [M-VAVE's workbench](https://open.m-vave.com/fm1-workbench). Restore your backup afterwards: HEAVY ROLLA's beats stay in the storage until something else writes over them.

## Controls

<img src="docs/controls.svg" width="880" alt="The FM-1 in HEAVY ROLLA: steer with OCT− and OCT+, drive with GLO, reverse with REC. Black keys jump to a break, white keys are FX while held.">

| Control | What it does |
| --- | --- |
| **OCT− / OCT+** | Steer (you can turn on the spot) |
| **GLO** | Drive. Let go and you stop, and stay on that beat |
| **REC** | Reverse |
| **PLAY** | Start. Again: stop, back at the logo |
| **White keys** | 16 FX, while held: braker, stutter 16, stutter triplet, stutter 32, pitch down, pitch up, gate, filter down, filter up, mangle, flange, deep flange, half speed, bitcrush, echo, reverse |
| **FX** | A random one of those, while held |
| **Black keys** | Jump to one of 11 spots. The break switches on the next 16th, in time, so you can juggle them |
| **SAVE**, then a black key | Save where you are to that key. SAVE again cancels |
| **SAVE** held while switching on | Put the original 11 spots back |
| **KNOB1** | Low pass ← off → high pass |
| **KNOB2** | Mangle ← off → roll |
| **KNOB3** | Stretch ← off → flanger |
| **KNOB4** | Slow siren ← off → fast siren. Works with the beats stopped too, as a dub siren |
| **EDIT** | All four knobs off |
| **PRESETS** | Tempo (a MIDI clock takes over while there is one) |
| **ALGORITHM** | Blend: how far neighbouring beats mix in |
| **SELECT** | Screen colour |
| **HOME** | Warp to a random beat |
| **MASTER** | Volume |

## MIDI sync

HEAVY ROLLA follows MIDI clock over USB, the MIDI input or Bluetooth. Turn on clock (sync) output to the FM-1 in your DAW or drum machine: its tempo, Start, Stop, Continue and song position all work. If everything sounds slightly late, use your DAW's MIDI clock offset. It does not send clock.

Notes and controllers work too, on any channel, so a DAW can play it:

| MIDI | What it does |
| --- | --- |
| Notes 53–79 | The FM-1's own keys. Black notes switch to a spot on the 16th they are on, white notes hold an FX |
| CC 20, 21, 22, 23 | KNOB1–4: 0–63 one side, 64 off, 65–127 the other |
| CC 24 | Blend |

Notes 53–79 are F3–G5 on the FM-1, but many DAWs, such as Ableton Live, call them F2–G4.

## The beats

The 180 one-bar breaks are AI generated, then squeezed to 1 bit per sample at 11 kHz so they all fit in half a megabyte. That is where the crunch comes from. They are in [`docs/heavyrolla.pack`](docs/heavyrolla.pack).

## Build

HEAVY ROLLA is built on [M-VAVE's FM1 Open SDK](https://github.com/m-vave/fm1_open) (V14). GitHub Actions builds every push, and attaches the firmware to a release for every `v*` tag: see [`.github/workflows/firmware.yml`](.github/workflows/firmware.yml). To build on Windows with the JieLi 2.5.3 toolchain:

~~~powershell
./sdk/Build.ps1 -FirmwareOnly -Toolchain C:\JL\pi32
~~~

The HEAVY ROLLA code is `app/bb_*.c`: `bb_ui` (controls), `bb_view` (3D and words), `bb_engine` (playback and chopping), `bb_fx`, `bb_pack` and `bb_upload` (the beats). The tests in `hosttest/` run on a normal computer; each file starts with how to run it. `bb_ui_host` plays the whole app from a script and writes what the screen shows.

## Thanks

The 1-bit audio codec follows the structure of the [SEA codec](https://github.com/Daninet/sea-codec) (MIT) and ferluht's [fm1-lofi-sampler](https://github.com/ferluht/fm1-lofi-sampler) (GPL-3.0). The Firmware Hub and its makers showed how far the FM-1 can go.

MANGLE was inspired by the break generator in [CHOPPAH](https://github.com/profikid/fm1-break-choppah) by profikid. The code is our own, but the push to go wilder came from there. If you like chopping breaks, try it.

## Licence

The app is GPL-3.0 with M-VAVE's [FM1 SDK linking exception](LICENSE.md). The SDK engine library is M-VAVE's, under its own terms: see [THIRD_PARTY.md](THIRD_PARTY.md). Made by Go Nuclear. An independent project, not affiliated with M-VAVE.
