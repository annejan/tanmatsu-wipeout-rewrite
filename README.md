# wipEout for the Tanmatsu

[wipEout Rewrite](https://github.com/phoboslab/wipeout-rewrite) by phoboslab,
on the [Tanmatsu](https://badge.team) badge (ESP32-P4, no GPU).

Status: it plays on the badge: menus, intro, races, sound, music, saved games, the
keyboard and a USB gamepad. The picture is 400x240 at twice the size. A race runs
at 35 fps on average, 23 in the busiest scenes and 46 at best. Menus run at 60.
A championship played to the end is not tested.

Install it from the badge's app repository (wipEout), or take the binary from the
[releases](https://github.com/annejan/tanmatsu-wipeout-rewrite/releases).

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
| Volume keys | volume; the game starts at the launcher's |
| Power button | back to the launcher |

A USB gamepad works too: the d-pad or the left stick steers, A is thrust, X
fires, Y changes the view, and the shoulder buttons or the triggers are the air
brakes. Options, Controls changes them. With a hub, a mouse or a keyboard can be
plugged in and out beside it.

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
window (`tools/host/game_main.c`). `make -C tools/host pad` tests the gamepad code.

## Licence

| Part | Licence |
|---|---|
| The port: everything outside the submodules | MIT, a few files BSD-2-Clause and CC0-1.0 |
| `components/wipeout/wipeout-rewrite` by phoboslab | **none**; its README forbids use in a commercial release |
| `port-kit`, the parts used here | MIT, BSD-2-Clause, Unlicense OR CC0-1.0 |
| ESP-IDF and the badge's drivers, in the app | Apache-2.0, MIT, BSD-3-Clause |

wipEout Rewrite's README also says that its code may or may not be based on the PC
source code that leaked in 2022. Do not sell the app or put it behind advertising.
If you hold rights to any of this and want it gone, open an issue.

wipEout is a trademark of its owner. This project has no connection with Sony
Interactive Entertainment or Psygnosis.
