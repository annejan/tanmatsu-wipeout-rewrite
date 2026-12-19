// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// wipEout Rewrite on the Tanmatsu: the game task, the paths on the SD card
// and the way back to the launcher.

#pragma once

#include <stdbool.h>

#define WO_SD_MOUNT "/sd"
// The folder with the game's data, as the player sees it on the card. The
// engine's own paths start with "wipeout/". Saved games and the log go in it.
#define WO_FOLDER   "/wipeout"
#define WO_DATA_DIR WO_SD_MOUNT WO_FOLDER

typedef void (*wo_fatal_fn)(const char* message);

// Starts the game in a task of its own and returns. `fatal` shows a message,
// waits for a key and goes to the launcher.
void wo_tanmatsu_start(wo_fatal_fn fatal);

// The power button: the game stops after its frame. If it does not within a
// few seconds, or on a second press, the badge goes to the launcher anyway.
void wo_tanmatsu_leave(void);

// Stops sound, picture and USB and goes to the launcher.
void wo_tanmatsu_quit(void) __attribute__((noreturn));
