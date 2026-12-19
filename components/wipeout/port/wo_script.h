// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// Keys from a text, for tests without a player: the same script on the PC
// (tools/host/game_main.c) and on the badge (autorun.txt) makes the same
// pictures. "frame:button[:frames held]", comma separated, with the names of
// src/input.c: 60:RETURN,200:X:300

#pragma once

#include <stdio.h>
#include <string.h>

#include "input.h"

static inline void wo_script_keys(const char* script, int frame) {
    for (const char* p = script; p != NULL && *p != 0; p = strchr(p, ','), p = p ? p + 1 : NULL) {
        int  from = 0, held = 2;
        char name[32];
        if (sscanf(p, "%d:%31[^:,\r\n]:%d", &from, name, &held) < 2) {
            continue;
        }
        const button_t button = input_name_to_button(name);
        if (button == INPUT_INVALID) {
            continue;
        }
        if (frame == from) {
            input_set_button_state(button, 1.0f);
        } else if (frame == from + held) {
            input_set_button_state(button, 0.0f);
        }
    }
}
