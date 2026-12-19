# wipEout for the Tanmatsu

[wipEout Rewrite](https://github.com/phoboslab/wipeout-rewrite) by phoboslab,
on the [Tanmatsu](https://badge.team) badge (ESP32-P4, no GPU).

Status: it builds, and the whole game runs on a PC with the port's renderer.
It has not run on a badge yet.

## Game data

The app has no game data. Make the folder from your own disc, the
PlayStation's NTSC version (SCUS-94301) as a `.cue` with one `.bin` for each
track:

```
tools/data/prepare_data.py WipEout.cue /path/to/sdcard
```

It writes the folder `wipeout` (130 MB): the game's files, the 8 music tracks
as QOA and the intro as MPEG-1. Two menu models that wipEout Rewrite takes from
the PC version (`common/leeg`, `common/msdos`) are made from the disc's own.
It needs Python 3, a C compiler and ffmpeg.

Saved games (`save.dat`) go in the same folder.

## Keys

| Key | |
|---|---|
| Arrows | steer, nose up and down; menus |
| X | thrust; select in menus |
| Z | fire |
| C, V | air brake left, right; back in menus |
| A | change the view |
| Enter | start; pause |
| Esc | pause; quit |
| Volume keys | volume |
| Power button | back to the launcher |

A USB gamepad works too: the d-pad or the left stick steers, A is thrust, X
fires, Y changes the view, and the shoulder buttons or the triggers are the air
brakes. Options, Controls changes them.

Options, Video: resolution NATIVE is 400x240 over the whole panel, 240P is
320x240 in the shape of a television, 480P is the panel's own 800x480 (slow).
The CRT effect does nothing here.

## Building

```
git submodule update --init
echo /path/to/esp-idf-v6.0.2 > .IDF_PATH
make build              # debug: writes /wipeout/log.txt on the card
make build RELEASE=1
make badgelink install run
```

`make -C tools/host test` compares the port's renderer with upstream's software
renderer on a PC. `make -C tools/host game` builds the whole game without a
window (`tools/host/game_main.c`).

## Licence

The port is MIT, with a few files under BSD-2-Clause and CC0-1.0. wipEout
Rewrite itself has no licence: see `LICENSE`.
