// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "types.h"

#define WO_MAX_WIDTH  800
#define WO_MAX_HEIGHT 480

typedef struct {
    uint32_t frames;
    uint32_t pushed;      // triangles the game offered
    uint32_t drawn;       // triangles that reach the screen
    uint32_t dropped;     // no room in the list
    int64_t  game_us;     // from the start of a frame to its end: game and triangle set-up
    int64_t  wait_us;     // the game core with nothing left to do
    int64_t  raster_us;   // both cores, inside the rasteriser
    int64_t  present_us;  // the second core, waiting for the panel
} wo_render_stats_t;

// The sums since the last call.
void wo_render_take_stats(wo_render_stats_t* out);

// Waits until no triangle of an earlier frame can read a texture any more.
void wo_render_wait_idle(void);

// Can a triangle inside this sphere be in the picture? In the space of the model
// matrix, which must not scale.
bool wo_render_sphere_visible(vec3_t center, float radius);

// Debug builds: measures the drawing of the last frame in several ways.
void wo_render_bench(void (*report)(const char* name, uint32_t cycles, uint32_t instructions, uint32_t triangles));
