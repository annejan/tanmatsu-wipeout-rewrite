// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The whole game on the PC with the port's renderer and no window. Time runs
// at 30 frames a second whatever the PC does, and a script presses the keys.
//   game <folder that holds wipeout/> <frames> <folder for pictures> [every n] [script]
// The script is "frame:button[:frames held]", comma separated, with the names
// of src/input.c: 60:RETURN,200:X:300
// The number of frames, triangles and the time of the rasteriser go to stdout.

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "host.h"
#include "input.h"
#include "platform.h"
#include "render.h"
#include "system.h"
#include "utils.h"
#include "wo_render.h"

static const char* root;
static int         frame;
static bool        quit;
static void (*mix)(float*, uint32_t);

void    platform_exit(void) { quit = true; }
vec2i_t platform_screen_size(void) { return vec2i(400, 240); }
double  platform_now(void) { return frame / 30.0; }
bool    platform_get_fullscreen(void) { return false; }
void    platform_set_fullscreen(bool f) { (void)f; }
void    platform_set_audio_mix_cb(void (*cb)(float*, uint32_t)) { mix = cb; }

static const char* at(const char* name) {
    static char path[512];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    return path;
}
bool     platform_asset_exists(const char* n) { return file_exists(at(n)); }
FILE*    platform_open_asset(const char* n, const char* m) { return fopen(at(n), m); }
uint8_t* platform_load_asset(const char* n, uint32_t* r) { return file_load(at(n), r); }
uint8_t* platform_load_userdata(const char* n, uint32_t* r) { (void)n; *r = 0; return NULL; }
uint32_t platform_store_userdata(const char* n, void* b, int32_t l) { (void)n; (void)b; return l; }

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "game <data> <frames> <pictures> [every n] [script]\n");
        return 2;
    }
    root                = argv[1];
    const int   frames  = atoi(argv[2]);
    const int   every   = argc > 4 ? atoi(argv[4]) : 30;
    const char* script  = argc > 5 ? argv[5] : "";
    setvbuf(stdout, NULL, _IOLBF, 0);
    system_init();
    uint32_t most = 0;
    for (frame = 1; frame <= frames && !quit; frame++) {
        char copy[4096];
        snprintf(copy, sizeof(copy), "%s", script);
        for (char* p = strtok(copy, ","); p; p = strtok(NULL, ",")) {
            int  from, held = 2;
            char name[32];
            if (sscanf(p, "%d:%31[^:]:%d", &from, name, &held) < 2) continue;
            const button_t b = input_name_to_button(name);
            if (b == INPUT_INVALID) { fprintf(stderr, "no button %s\n", name); return 2; }
            if (frame == from) input_set_button_state(b, 1.0f);
            if (frame == from + held) input_set_button_state(b, 0.0f);
        }
        system_update();
        float samples[1470 * 2];
        if (mix) mix(samples, 1470 * 2);
        const uint32_t tris = render_frame_get_stats()->num_tris;
        most = tris > most ? tris : most;
        if (every && frame % every == 0) {
            wo_render_wait_idle();
            char path[512];
            snprintf(path, sizeof(path), "%s/f%05d.ppm", argv[3], frame);
            host_write_ppm(path, host_shown, host_shown_w, host_shown_h);
        }
    }
    wo_render_stats_t s;
    wo_render_wait_idle();
    wo_render_take_stats(&s);
    printf("%u frames, %.0f of %.0f triangles a frame, %u at most, %u dropped, raster %.2f ms a frame\n", s.frames,
           (double)s.drawn / s.frames, (double)s.pushed / s.frames, most, s.dropped, s.raster_us / 1000.0 / s.frames);
    return 0;
}
