# wipEout for the Tanmatsu

[wipEout Rewrite](https://github.com/phoboslab/wipeout-rewrite) by phoboslab,
on the [Tanmatsu](https://badge.team) badge (ESP32-P4, no GPU).

Status: it builds, and its renderer is tested on a PC. It has not run on a
badge yet.

## Game data

The app has no game data. Put your own in the folder `wipeout` in the root of
the SD card:

```
/wipeout/common/      models and textures (the PlayStation's NTSC version,
                      and some menu models of the PC version: msdos, pad1, ...)
/wipeout/sound/       wipeout.vb
/wipeout/textures/
/wipeout/track01/ to /wipeout/track14/
/wipeout/music/       track01.qoa to track11.qoa (optional, QOA format)
/wipeout/intro.mpeg   the intro as MPEG-1 (optional)
```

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

A USB gamepad works too. The sticks must be bound in Options, Controls.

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
