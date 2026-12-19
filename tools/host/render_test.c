// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// Draws the same random scenes with upstream's software renderer (its names
// prefixed with up_) and with port/wo_render.c, and compares the pictures.
// Upstream's has no fade and no colours brighter than the texture, so the
// scenes stay near and at or below 128.
//   render_test [scenes] [folder for pictures]

#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "mem.h"
#include "platform.h"
#include "render.h"
#include "utils.h"
#include "wo_render.h"

#define UP(ret, name, args) ret up_##name args;
UP(void, render_init, (vec2i_t))
UP(void, render_frame_prepare, (void))
UP(void, render_frame_end, (void))
UP(void, render_set_view, (vec3_t, vec3_t))
UP(void, render_set_view_2d, (void))
UP(void, render_set_cull_backface, (bool))
UP(void, render_set_depth_write, (bool))
UP(void, render_set_blend_mode, (render_blend_mode_t))
UP(void, render_push_tris, (tris_t, uint16_t))
UP(void, render_push_sprite, (vec3_t, vec2i_t, rgba_t, uint16_t))
UP(void, render_push_2d, (vec2i_t, vec2i_t, rgba_t, uint16_t))
UP(uint16_t, render_texture_create, (uint32_t, uint32_t, rgba_t*))

static rgba_t up_screen[800 * 480];
static int    W = 400, H = 240;
rgba_t*       platform_get_screenbuffer(int32_t* pitch) {
    *pitch = W * 4;
    return up_screen;
}

static float rf(float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; }

static rgba_t color(bool alpha) {
    return rgba(rand() % 129, rand() % 129, rand() % 129, alpha ? 40 + rand() % 200 : 255);
}

#define BOTH(call) do { render_##call; up_render_##call; } while (0)

static void scene(int kind) {
    BOTH(frame_prepare());
    // BOTH() evaluates its arguments twice: no rf() in there.
    const vec3_t eye = vec3(rf(-500, 500), rf(-500, 500), rf(-500, 500)), look = vec3(rf(-1, 1), rf(-3, 3), rf(-1, 1));
    BOTH(set_view(eye, look));
    BOTH(set_blend_mode(RENDER_BLEND_NORMAL));
    BOTH(set_cull_backface(kind & 1));
    const int n = 200;
    for (int i = 0; i < n; i++) {
        const bool   alpha = i > n * 3 / 4;
        const rgba_t flat  = color(alpha);
        if (i == n * 3 / 4 + 1) {
            BOTH(set_depth_write(false));
        }
        if (i == n * 7 / 8) {
            BOTH(set_blend_mode(RENDER_BLEND_LIGHTER));
        }
        const vec3_t at = vec3(rf(-8000, 8000), rf(-8000, 8000), rf(-8000, 8000));
        const float  s  = rf(100, 4000);
        tris_t       t;
        for (int k = 0; k < 3; k++) {
            t.vertices[k].pos   = vec3_add(at, vec3(rf(-s, s), rf(-s, s), rf(-s, s)));
            t.vertices[k].uv    = vec2(rf(0, 64), rf(0, 32));
            t.vertices[k].color = kind & 2 ? color(alpha) : flat;
        }
        BOTH(push_tris(t, 1 + i % 3));
        if (i % 10 == 0) {
            BOTH(push_sprite(at, vec2i(500, 300), flat, 1 + i % 3));
        }
    }
    BOTH(set_blend_mode(RENDER_BLEND_NORMAL));
    BOTH(set_cull_backface(true));
    BOTH(set_view_2d());
    for (int i = 0; i < 20; i++) {
        const vec2i_t pos = vec2i(rand() % W - 20, rand() % H - 20), size = vec2i(1 + rand() % 90, 1 + rand() % 60);
        const rgba_t  c   = color(i & 1);
        BOTH(push_2d(pos, size, c, i % 4));
    }
    BOTH(frame_end());
    wo_render_wait_idle();
}

int main(int argc, char** argv) {
    const int   scenes = argc > 1 ? atoi(argv[1]) : 100;
    const char* dir    = argc > 2 ? argv[2] : NULL;
    render_init(vec2i(W, H));
    up_render_init(vec2i(W, H));
    for (int i = 0; i < 3; i++) {
        static rgba_t px[64 * 32];
        for (int k = 0; k < 64 * 32; k++) {
            const int x = k % 64, y = k / 64;
            px[k] = rgba((x * 4) & 0xf8, (y * 8) & 0xf8, ((x ^ y) * 4) & 0xf8, i == 2 && (x / 8 + y / 8) % 2 ? 0 : 255);
        }
        const uint16_t a = render_texture_create(64, 32, px), b = up_render_texture_create(64, 32, px);
        error_if(a != b, "texture numbers differ");
    }
    double worst = 0, sum = 0;
    int worst_scene = -1;
    for (int i = 0; i < scenes; i++) {
        srand(i + 1);
        scene(i & 3);
        long off = 0;
        for (int k = 0; k < W * H; k++) {
            const rgba_t u = up_screen[k];
            const int    r = (host_shown[k] >> 11) * 8, g = ((host_shown[k] >> 5) & 63) * 4, b = (host_shown[k] & 31) * 8;
            if (abs(r - u.r) > 24 || abs(g - u.g) > 24 || abs(b - u.b) > 24) {
                off++;
            }
        }
        const double part = 100.0 * off / (W * H);
        sum += part;
        if (part > worst) {
            worst = part;
            worst_scene = i;
        }
        if (dir && (i < 4)) {
            char path[256];
            snprintf(path, sizeof(path), "%s/new%d.ppm", dir, i);
            host_write_ppm(path, host_shown, W, H);
            static uint16_t up565[800 * 480];
            for (int k = 0; k < W * H; k++) {
                up565[k] = (up_screen[k].r >> 3) << 11 | (up_screen[k].g >> 2) << 5 | up_screen[k].b >> 3;
            }
            snprintf(path, sizeof(path), "%s/up%d.ppm", dir, i);
            host_write_ppm(path, up565, W, H);
        }
    }
    printf("%d scenes: %.2f%% of the pixels differ on average, %.2f%% in the worst (scene %d)\n", scenes, sum / scenes, worst, worst_scene);
    return worst > 8.0;
}
