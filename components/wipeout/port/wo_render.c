// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The renderer of wipEout Rewrite (src/render.h) for two cores without a GPU.
//
// The game core transforms, clips and sets up each triangle as the game
// pushes it, and keeps it in a list. At the end of the frame the list goes to
// the rasteriser, and the game core goes on with the next frame. The picture
// is drawn in bands of a few lines. A band's colour and depth live in
// internal RAM, so that only textures, triangles and the finished band cross
// the PSRAM bus. The second core takes band after band; the game core helps
// when it has to wait anyway.
//
// The look is that of upstream's GL shader (src/render_gl.c): a vertex colour
// of 128 is the texture's own colour and brighter ones go up to twice that,
// and geometry fades out between RENDER_FADEOUT_NEAR and RENDER_FADEOUT_FAR.
// Textures are RGB555 with one bit of alpha: the game's images are 15-bit to
// begin with.

#include "wo_render.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "mem.h"
#include "platform.h"
#include "render.h"
#include "utils.h"
#include "wo_os.h"

#define NEAR_PLANE   16.0f
#define FAR_PLANE    64000.0f
#define TEXTURES_MAX 1024
#define TRIS_MAX     8192

// 16 lines of 400 pixels, or 8 of 800: the same memory.
#define BAND_PIXELS (400 * 16)
#define BANDS_MAX   (WO_MAX_HEIGHT / 8)
// Perspective is exact every SPAN pixels, and linear in between.
#define SPAN_SHIFT 4
#define SPAN       (1 << SPAN_SHIFT)

#define TEXEL_SOLID 0x8000u

typedef struct {
    vec2i_t   size;
    uint16_t* pixels;  // bit 15 solid, then 5 bits each of red, green, blue
} texture_t;

enum { Z_OFF, Z_TEST, Z_TEST_WRITE };
enum { MIX_SOLID, MIX_ALPHA, MIX_ADD };

// A triangle, ready to draw. Values over the screen are planes: the value at
// the reference point (ax, ay) and its steps in x and y.
typedef struct {
    int16_t         y0, y1, y2;  // first line, first line of the lower part, line after the last
    uint8_t         mode;        // index in span_functions
    bool            long_left;
    float           xl, dxl;       // the long edge at line y0
    float           xs[2], dxs[2];  // the short edges, at lines y0 and y1
    float           ax, ay;
    float           q, qx, qy;  // 1 / w
    float           u, ux, uy;  // u / w
    float           v, vx, vy;
    float           depth_scale;
    const uint16_t* texels;
    uint16_t        tw, th;
    // Red, green, blue (128 is 1.0) and alpha (0 to 255). One colour: c is
    // the colour itself. Else planes of colour / w.
    float           c[4], cx[4], cy[4];
} tri_t;

typedef struct {
    tri_t*     tris;
    uint32_t   len;
    int        width, height;
    int        band_lines, bands;
    uint32_t   band_start[BANDS_MAX + 1];
    uint16_t*  band_tris;  // the triangles of each band, in the order of drawing
    uint16_t*  picture;
    atomic_int next_band;
    atomic_int bands_done;
    wo_sem_t   offered;  // given when the picture has gone to the panel
    bool       in_flight;
} job_t;

typedef struct {
    uint16_t* color;
    int32_t*  depth;
} band_memory_t;

static job_t         jobs[2];
static int           building;  // the job that gets the game's triangles
static band_memory_t band_memory[2];
static wo_sem_t      work;  // given when a job is ready for the second core
static job_t*        work_job;
static bool          started;

static vec2i_t screen_size;
static vec2i_t next_screen_size;
static vec2i_t native_size;

static mat4_t  view_mat, sprite_mat, projection_mat, mvp_mat;
static float   half_w, half_h, inv_fx, inv_fy;
static vec2_t  screen_offset;
static bool    is_2d;
static bool    depth_write, depth_test;
// On from the start, as in the GL renderer: the fins of the ships have two faces
// in one plane.
static bool    cull_backface = true;
static float   depth_scale = 1.0f;
static int     blend_mode;

static texture_t textures[TEXTURES_MAX];
static uint32_t  textures_len;
uint16_t         RENDER_NO_TEXTURE;

static render_stats_t    running_stats, end_stats;
static wo_render_stats_t stats;
static atomic_int        raster_us;
static int64_t           frame_start;

static inline int32_t clampi(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// The first pixel centre at or after x, as a pixel number. Limited to a range
// that fits an int.
static inline int32_t first_pixel(float x) {
    x = clampf(x, -4.0f, 4096.0f) + (8.0f - 0.5f);
    const int32_t i = (int32_t)x;
    return i + ((float)i < x ? 1 : 0) - 8;
}

// Drawing -------------------------------------------------------------------

typedef struct {
    int32_t         u, v, z, c[4];  // 16.16, depth in a scale of its own
    int32_t         du, dv, dz, dc[4];
    const uint16_t* texels;
    int32_t         tw;
} span_t;

// 1 / w as an integer, for the depth: large is near. NEAR_PLANE gives 2^30.
#define DEPTH_ONE (1073741824.0f * NEAR_PLANE)

// n pixels, n at most SPAN. The constant arguments make one function for each
// kind of triangle.
static inline __attribute__((always_inline)) void draw_span(uint16_t* restrict out, int32_t* restrict zbuf,
                                                            const span_t* s, int n, const bool gouraud,
                                                            const int zmode, const int mix) {
    int32_t         u = s->u, v = s->v, z = s->z;
    int32_t         r = s->c[0], g = s->c[1], b = s->c[2], a = s->c[3];
    const int32_t   du = s->du, dv = s->dv, dz = s->dz;
    const uint16_t* texels = s->texels;
    const int32_t   tw     = s->tw;
    int32_t         cr = r >> 16, cg = g >> 16, cb = b >> 16, ca = a >> 19;

    for (int i = 0; i < n; i++) {
        if (zmode == Z_OFF || z >= zbuf[i]) {
            const uint32_t t = texels[(v >> 16) * tw + (u >> 16)];
            if (t & TEXEL_SOLID) {
                if (gouraud) {
                    cr = r >> 16;
                    cg = g >> 16;
                    cb = b >> 16;
                    ca = a >> 19;
                }
                int32_t pr = (int32_t)((t >> 10) & 31) * cr >> 7;
                int32_t pg = (int32_t)((t >> 5) & 31) * cg >> 6;
                int32_t pb = (int32_t)(t & 31) * cb >> 7;
                pr         = pr > 31 ? 31 : pr;
                pg         = pg > 63 ? 63 : pg;
                pb         = pb > 31 ? 31 : pb;
                if (mix == MIX_SOLID) {
                    out[i] = (uint16_t)(pr << 11 | pg << 5 | pb);
                } else {
                    const int32_t old = out[i];
                    int32_t       or = old >> 11, og = (old >> 5) & 63, ob = old & 31;
                    const int32_t weight = ca + (ca >> 4);  // 0 to 32
                    if (mix == MIX_ALPHA) {
                        or += ((pr - or) * weight + 16) >> 5;
                        og += ((pg - og) * weight + 16) >> 5;
                        ob += ((pb - ob) * weight + 16) >> 5;
                    } else {
                        or += (pr * weight + 16) >> 5;
                        og += (pg * weight + 16) >> 5;
                        ob += (pb * weight + 16) >> 5;
                        or = or > 31 ? 31 : or ;
                        og = og > 63 ? 63 : og;
                        ob = ob > 31 ? 31 : ob;
                    }
                    out[i] = (uint16_t)(or << 11 | og << 5 | ob);
                }
                if (zmode == Z_TEST_WRITE) {
                    zbuf[i] = z;
                }
            }
        }
        u += du;
        v += dv;
        z += dz;
        if (gouraud) {
            r += s->dc[0];
            g += s->dc[1];
            b += s->dc[2];
            if (mix != MIX_SOLID) {
                a += s->dc[3];
            }
        }
    }
}

typedef void (*span_fn)(uint16_t* restrict, int32_t* restrict, const span_t*, int);

#define SPAN_FN(name, gouraud, zmode, mix)                                                              \
    static void name(uint16_t* restrict out, int32_t* restrict zbuf, const span_t* s, int n) {          \
        draw_span(out, zbuf, s, n, gouraud, zmode, mix);                                                \
    }
#define SPAN_FNS(z, zmode)                              \
    SPAN_FN(span_flat_solid_##z, false, zmode, MIX_SOLID) \
    SPAN_FN(span_flat_alpha_##z, false, zmode, MIX_ALPHA) \
    SPAN_FN(span_flat_add_##z, false, zmode, MIX_ADD)     \
    SPAN_FN(span_soft_solid_##z, true, zmode, MIX_SOLID)  \
    SPAN_FN(span_soft_alpha_##z, true, zmode, MIX_ALPHA)  \
    SPAN_FN(span_soft_add_##z, true, zmode, MIX_ADD)
SPAN_FNS(off, Z_OFF)
SPAN_FNS(test, Z_TEST)
SPAN_FNS(write, Z_TEST_WRITE)

#define SPAN_ROW(z) \
    span_flat_solid_##z, span_flat_alpha_##z, span_flat_add_##z, span_soft_solid_##z, span_soft_alpha_##z, span_soft_add_##z
static const span_fn span_functions[18] = {SPAN_ROW(off), SPAN_ROW(test), SPAN_ROW(write)};

static inline int span_mode(int zmode, bool gouraud, int mix) {
    return zmode * 6 + (gouraud ? 3 : 0) + mix;
}

// 65536 / n, for the last piece of a line.
static const int32_t part_of[SPAN + 1] = {0,    65536, 32768, 21845, 16384, 13107, 10922, 9362, 8192,
                                          7281, 6553,  5957,  5461,  5041,  4681,  4369,  4096};

static inline int32_t step_of(int32_t from, int32_t to, int n) {
    if (n == SPAN) {
        return (to - from) >> SPAN_SHIFT;
    }
    return (int32_t)((int64_t)(to - from) * part_of[n] >> 16);
}

static void draw_tri(const tri_t* t, int band_y0, int band_y1, int width, const band_memory_t* mem) {
    const int     y_from  = t->y0 > band_y0 ? t->y0 : band_y0;
    const int     y_to    = t->y2 < band_y1 ? t->y2 : band_y1;
    const bool    gouraud = (t->mode % 6) >= 3;
    const span_fn draw    = span_functions[t->mode];
    const float   u_max   = (float)t->tw * 65536.0f - 1.0f;
    const float   v_max   = (float)t->th * 65536.0f - 1.0f;

    span_t s;
    s.texels = t->texels;
    s.tw     = t->tw;
    for (int i = 0; i < 4; i++) {
        s.c[i]  = (int32_t)(t->c[i] * 65536.0f);
        s.dc[i] = 0;
    }

    for (int y = y_from; y < y_to; y++) {
        const int   part = y >= t->y1;
        const float xl   = t->xl + t->dxl * (float)(y - t->y0);
        const float xs   = t->xs[part] + t->dxs[part] * (float)(y - (part ? t->y1 : t->y0));
        int32_t     x    = first_pixel(t->long_left ? xl : xs);
        int32_t     end  = first_pixel(t->long_left ? xs : xl);
        x                = x < 0 ? 0 : x;
        end              = end > width ? width : end;
        if (x >= end) {
            continue;
        }

        uint16_t* out  = mem->color + (y - band_y0) * width;
        int32_t*  zbuf = mem->depth + (y - band_y0) * width;

        const float dy = (float)y + 0.5f - t->ay;
        float       dx = (float)x + 0.5f - t->ax;
        // Values at the start of the line.
        const float ql = t->q + t->qy * dy, ul = t->u + t->uy * dy, vl = t->v + t->vy * dy;
        float       q  = ql + t->qx * dx;
        q              = q < 1e-6f ? 1e-6f : q;
        float   w      = 65536.0f / q;
        int32_t u0     = (int32_t)clampf((ul + t->ux * dx) * w, 0.0f, u_max);
        int32_t v0     = (int32_t)clampf((vl + t->vx * dx) * w, 0.0f, v_max);
        int32_t z0     = (int32_t)clampf(q * t->depth_scale, 0.0f, 2147483000.0f);
        int32_t c0[4];
        if (gouraud) {
            for (int i = 0; i < 4; i++) {
                c0[i] = (int32_t)clampf((t->c[i] + t->cy[i] * dy + t->cx[i] * dx) * w, 0.0f, 255.0f * 65536.0f);
            }
        }

        while (x < end) {
            const int n = end - x < SPAN ? end - x : SPAN;
            // The values n pixels on: the last piece ends on its own last
            // pixel, so that nothing is read outside the triangle.
            const int reach = n == SPAN ? SPAN : n - 1;
            dx += (float)reach;
            q = ql + t->qx * dx;
            q = q < 1e-6f ? 1e-6f : q;
            w = 65536.0f / q;
            const int32_t u1 = (int32_t)clampf((ul + t->ux * dx) * w, 0.0f, u_max);
            const int32_t v1 = (int32_t)clampf((vl + t->vx * dx) * w, 0.0f, v_max);
            const int32_t z1 = (int32_t)clampf(q * t->depth_scale, 0.0f, 2147483000.0f);
            s.u              = u0;
            s.v              = v0;
            s.z              = z0;
            s.du             = step_of(u0, u1, reach);
            s.dv             = step_of(v0, v1, reach);
            s.dz             = step_of(z0, z1, reach);
            if (gouraud) {
                for (int i = 0; i < 4; i++) {
                    const int32_t c1 =
                        (int32_t)clampf((t->c[i] + t->cy[i] * dy + t->cx[i] * dx) * w, 0.0f, 255.0f * 65536.0f);
                    s.c[i]  = c0[i];
                    s.dc[i] = step_of(c0[i], c1, reach);
                    c0[i]   = c1;
                }
            }
            draw(out + x, zbuf + x, &s, n);
            u0 = u1;
            v0 = v1;
            z0 = z1;
            x += n;
        }
    }
}

// Takes bands of the job until none is left.
static void draw_bands(job_t* job, const band_memory_t* mem) {
    for (;;) {
        const int band = atomic_fetch_add(&job->next_band, 1);
        if (band >= job->bands) {
            return;
        }
        const int64_t start  = wo_time_us();
        const int     y0     = band * job->band_lines;
        const int     y1     = y0 + job->band_lines < job->height ? y0 + job->band_lines : job->height;
        const size_t  pixels = (size_t)job->width * (y1 - y0);
        memset(mem->color, 0, pixels * sizeof(uint16_t));
        memset(mem->depth, 0, pixels * sizeof(int32_t));
        for (uint32_t i = job->band_start[band]; i < job->band_start[band + 1]; i++) {
            draw_tri(&job->tris[job->band_tris[i]], y0, y1, job->width, mem);
        }
        memcpy(job->picture + (size_t)y0 * job->width, mem->color, pixels * sizeof(uint16_t));
        atomic_fetch_add(&raster_us, (int)(wo_time_us() - start));
        atomic_fetch_add(&job->bands_done, 1);
    }
}

static atomic_int present_us;

static void worker(void) {
    for (;;) {
        wo_sem_take(work);
        job_t* job = work_job;
        draw_bands(job, &band_memory[1]);
        while (atomic_load(&job->bands_done) < job->bands) {
            // The game core finishes its last band: well under a millisecond.
        }
        // One picture at a time waits for the panel: this paces the game.
        const int64_t start = wo_time_us();
        wo_present_wait();
        atomic_fetch_add(&present_us, (int)(wo_time_us() - start));
        wo_present(job->picture, job->width, job->height);
        wo_sem_give(job->offered);
    }
}

static void finish_job(job_t* job) {
    if (!job->in_flight) {
        return;
    }
    draw_bands(job, &band_memory[0]);
    const int64_t start = wo_time_us();
    wo_sem_take(job->offered);
    stats.wait_us += wo_time_us() - start;
    job->in_flight = false;
}

void wo_render_wait_idle(void) {
    finish_job(&jobs[building ^ 1]);
}

// Sorts the triangles into the bands they touch, in the order of drawing.
static void sort_into_bands(job_t* job) {
    uint32_t count[BANDS_MAX + 1] = {0};
    for (uint32_t i = 0; i < job->len; i++) {
        const int last = (job->tris[i].y2 - 1) / job->band_lines;
        for (int b = job->tris[i].y0 / job->band_lines; b <= last; b++) {
            count[b]++;
        }
    }
    uint32_t at = 0;
    for (int b = 0; b < job->bands; b++) {
        job->band_start[b] = at;
        at += count[b];
        count[b] = job->band_start[b];
    }
    job->band_start[job->bands] = at;
    for (uint32_t i = 0; i < job->len; i++) {
        const int last = (job->tris[i].y2 - 1) / job->band_lines;
        for (int b = job->tris[i].y0 / job->band_lines; b <= last; b++) {
            job->band_tris[count[b]++] = (uint16_t)i;
        }
    }
}

// Frames and state ----------------------------------------------------------

static void set_size(vec2i_t size) {
    screen_size       = size;
    half_w            = (float)size.x * 0.5f;
    half_h            = (float)size.y * 0.5f;
    const float fov   = (73.75f / 180.0f) * (float)M_PI;
    const float f     = 1.0f / tanf(fov / 2.0f);
    const float ratio = (float)size.x / (float)size.y;
    const float nf    = 1.0f / (NEAR_PLANE - FAR_PLANE);
    projection_mat    = mat4(f / ratio, 0, 0, 0,                        //
                             0, f, 0, 0,                                //
                             0, 0, (FAR_PLANE + NEAR_PLANE) * nf, -1,   //
                             0, 0, 2 * FAR_PLANE * NEAR_PLANE * nf, 0);
    inv_fx            = ratio / f;
    inv_fy            = 1.0f / f;
}

void render_init(vec2i_t size) {
    native_size      = size;
    next_screen_size = size;
    set_size(size);
    if (!started) {
        started = true;
        for (int i = 0; i < 2; i++) {
            jobs[i].tris      = wo_alloc_large(TRIS_MAX * sizeof(tri_t));
            jobs[i].band_tris = wo_alloc_large(TRIS_MAX * BANDS_MAX * sizeof(uint16_t));
            jobs[i].offered   = wo_sem_create();
            jobs[i].picture   = wo_picture(i);
            error_if(!jobs[i].tris || !jobs[i].band_tris || !jobs[i].picture, "No memory for the triangles");
            band_memory[i].color = wo_alloc_fast(BAND_PIXELS * sizeof(uint16_t));
            band_memory[i].depth = wo_alloc_fast(BAND_PIXELS * sizeof(int32_t));
            error_if(!band_memory[i].color || !band_memory[i].depth, "No memory for the bands");
        }
        work = wo_sem_create();
        error_if(!wo_worker_start(worker), "Could not start the second core");
    }
    textures_len = 0;
    render_textures_reset(0);
}

void render_cleanup(void) {
    wo_render_wait_idle();
}

void render_set_screen_size(vec2i_t size) {
    native_size      = size;
    next_screen_size = size;
}

// "Native" is twice the pixels of the panel, over its full width. "240p" is
// the shape of the original on a television. "480p" is the panel itself.
// Takes effect at the next frame: this one is already half drawn.
void render_set_resolution(render_resolution_t res) {
    next_screen_size = res == RENDER_RES_240P   ? vec2i(320, 240)
                       : res == RENDER_RES_480P ? vec2i(WO_MAX_WIDTH, WO_MAX_HEIGHT)
                                                : native_size;
}

void render_set_post_effect(render_post_effect_t post) {
    (void)post;
}

vec2i_t render_size(void) {
    return screen_size;
}

void render_frame_prepare(void) {
    if (next_screen_size.x != screen_size.x || next_screen_size.y != screen_size.y) {
        set_size(next_screen_size);
    }
    frame_start     = wo_time_us();
    job_t* job      = &jobs[building];
    job->len        = 0;
    job->width      = screen_size.x;
    job->height     = screen_size.y;
    job->band_lines = BAND_PIXELS / job->width;
    if (job->band_lines > 16) {
        job->band_lines = 16;
    }
    job->bands    = (job->height + job->band_lines - 1) / job->band_lines;
    running_stats = (render_stats_t){0};
    screen_offset = vec2(0, 0);
    depth_scale   = 1.0f;
    depth_test    = true;
    depth_write   = true;
}

void render_frame_end(void) {
    job_t* job = &jobs[building];
    sort_into_bands(job);
    end_stats = running_stats;
    stats.drawn += job->len;
    stats.game_us += wo_time_us() - frame_start;
    stats.frames++;

    // The frame before this one must have left for the panel: its list is the
    // next to build, and this job's picture is free from then on.
    finish_job(&jobs[building ^ 1]);

    atomic_store(&job->bands_done, 0);
    atomic_store(&job->next_band, 0);
    job->in_flight = true;
    work_job       = job;
    wo_sem_give(work);
    building ^= 1;
}

const render_stats_t* render_frame_get_stats(void) {
    return &end_stats;
}

void wo_render_take_stats(wo_render_stats_t* out) {
    *out            = stats;
    out->raster_us  = atomic_exchange(&raster_us, 0);
    out->present_us = atomic_exchange(&present_us, 0);
    stats           = (wo_render_stats_t){0};
}

void render_set_view(vec3_t pos, vec3_t angles) {
    depth_write = true;
    depth_test  = true;
    is_2d       = false;

    view_mat = mat4_identity();
    mat4_set_translation(&view_mat, vec3(0, 0, 0));
    mat4_set_roll_pitch_yaw(&view_mat, vec3(angles.x, -angles.y + M_PI, angles.z + M_PI));
    mat4_translate(&view_mat, vec3_inv(pos));
    mat4_set_yaw_pitch_roll(&sprite_mat, vec3(-angles.x, angles.y - M_PI, 0));
    render_set_model_mat(&mat4_identity());
}

void render_set_view_2d(void) {
    depth_test  = false;
    depth_write = false;
    is_2d       = true;
}

void render_set_model_mat(mat4_t* m) {
    mat4_t vm;
    mat4_mul(&vm, &view_mat, m);
    mat4_mul(&mvp_mat, &projection_mat, &vm);
    // A 2D view has no model matrices: object_draw() comes after
    // render_set_view().
}

void render_set_depth_write(bool enabled) {
    depth_write = enabled;
}

void render_set_depth_test(bool enabled) {
    depth_test = enabled;
}

// The game uses 0 and -32 (shadows and particles, a little nearer than what
// they lie on): 1/256 of the distance.
void render_set_depth_offset(float offset) {
    depth_scale = 1.0f - offset * (1.0f / 8192.0f);
}

void render_set_screen_position(vec2_t pos) {
    screen_offset = vec2(pos.x, -pos.y);
}

void render_set_blend_mode(render_blend_mode_t mode) {
    blend_mode = mode;
}

void render_set_cull_backface(bool enabled) {
    cull_backface = enabled;
}

vec3_t render_transform(vec3_t pos) {
    return vec4_perspective_divide(vec3_transform_perspective(vec3_transform(pos, &view_mat), &projection_mat));
}

// Triangle set-up -----------------------------------------------------------

typedef struct {
    float x, y, w;  // in front of the eye: clip space. On the screen: pixels, w is 1 / w.
    float u, v;
    float c[4];
} corner_t;

static inline void plane(float d1x, float d1y, float d2x, float d2y, float inv, float v0, float v1,
                         float v2, float* v, float* vx, float* vy) {
    const float e1 = v1 - v0, e2 = v2 - v0;
    *v  = v0;
    *vx = (e1 * d2y - e2 * d1y) * inv;
    *vy = (e2 * d1x - e1 * d2x) * inv;
}

// Three corners on the screen.
static void add_tri(const corner_t* a, const corner_t* b, const corner_t* c, const texture_t* tex, bool gouraud) {
    const float d1x = b->x - a->x, d1y = b->y - a->y;
    const float d2x = c->x - a->x, d2y = c->y - a->y;
    const float area = d1x * d2y - d2x * d1y;
    // y points down here and up in the GL renderer: the sign is the other way.
    if (cull_backface && area >= 0.0f) {
        return;
    }
    if (area > -1e-4f && area < 1e-4f) {
        return;
    }
    const float min_x = min(a->x, min(b->x, c->x)), max_x = max(a->x, max(b->x, c->x));
    if (max_x < 0.0f || min_x > (float)screen_size.x) {
        return;
    }

    const corner_t *top = a, *mid = b, *low = c;
    if (mid->y < top->y) {
        swap(top, mid);
    }
    if (low->y < mid->y) {
        swap(mid, low);
    }
    if (mid->y < top->y) {
        swap(top, mid);
    }
    const int32_t y0 = clampi(first_pixel(top->y), 0, screen_size.y);
    const int32_t y2 = clampi(first_pixel(low->y), 0, screen_size.y);
    if (y0 >= y2) {
        return;
    }
    const int32_t y1 = clampi(first_pixel(mid->y), y0, y2);

    job_t* job = &jobs[building];
    if (job->len >= TRIS_MAX) {
        stats.dropped++;
        return;
    }
    tri_t* t = &job->tris[job->len++];
    running_stats.num_tris++;

    t->y0             = (int16_t)y0;
    t->y1             = (int16_t)y1;
    t->y2             = (int16_t)y2;
    const float line0 = (float)y0 + 0.5f, line1 = (float)y1 + 0.5f;
    t->dxl = (low->x - top->x) / (low->y - top->y);
    t->xl  = top->x + (line0 - top->y) * t->dxl;
    if (y1 > y0) {
        t->dxs[0] = (mid->x - top->x) / (mid->y - top->y);
        t->xs[0]  = top->x + (line0 - top->y) * t->dxs[0];
    }
    if (y2 > y1) {
        t->dxs[1] = (low->x - mid->x) / (low->y - mid->y);
        t->xs[1]  = mid->x + (line1 - mid->y) * t->dxs[1];
    }
    // Is the middle corner to the right of the long edge?
    t->long_left = mid->x > top->x + (mid->y - top->y) * t->dxl;

    const float inv = 1.0f / area;
    t->ax           = a->x;
    t->ay           = a->y;
    plane(d1x, d1y, d2x, d2y, inv, a->w, b->w, c->w, &t->q, &t->qx, &t->qy);
    plane(d1x, d1y, d2x, d2y, inv, a->u * a->w, b->u * b->w, c->u * c->w, &t->u, &t->ux, &t->uy);
    plane(d1x, d1y, d2x, d2y, inv, a->v * a->w, b->v * b->w, c->v * c->w, &t->v, &t->vx, &t->vy);
    for (int i = 0; i < 4; i++) {
        if (gouraud) {
            plane(d1x, d1y, d2x, d2y, inv, a->c[i] * a->w, b->c[i] * b->w, c->c[i] * c->w, &t->c[i], &t->cx[i], &t->cy[i]);
        } else {
            t->c[i] = a->c[i];
        }
    }
    t->depth_scale = DEPTH_ONE * depth_scale;
    t->texels      = tex->pixels;
    t->tw          = (uint16_t)tex->size.x;
    t->th          = (uint16_t)tex->size.y;

    const bool solid = a->c[3] >= 255.0f && b->c[3] >= 255.0f && c->c[3] >= 255.0f;
    const int  mix   = blend_mode == RENDER_BLEND_LIGHTER ? MIX_ADD : (solid ? MIX_SOLID : MIX_ALPHA);
    const int  zmode = !depth_test ? Z_OFF : (depth_write ? Z_TEST_WRITE : Z_TEST);
    t->mode          = (uint8_t)span_mode(zmode, gouraud, mix);
}

static inline void to_screen(corner_t* c) {
    const float q = 1.0f / c->w;
    c->x          = half_w + (c->x * q + screen_offset.x) * half_w;
    c->y          = half_h - (c->y * q + screen_offset.y) * half_h;
    c->w          = q;
}

static inline void between(const corner_t* a, const corner_t* b, corner_t* out) {
    const float t = (NEAR_PLANE - a->w) / (b->w - a->w);
    out->x        = a->x + (b->x - a->x) * t;
    out->y        = a->y + (b->y - a->y) * t;
    out->w        = NEAR_PLANE;
    out->u        = a->u + (b->u - a->u) * t;
    out->v        = a->v + (b->v - a->v) * t;
    for (int i = 0; i < 4; i++) {
        out->c[i] = a->c[i] + (b->c[i] - a->c[i]) * t;
    }
}

// upstream: v_color.a *= smoothstep(far, near, distance)
static inline float fade(float dist_sq) {
    if (dist_sq <= (float)(RENDER_FADEOUT_NEAR * RENDER_FADEOUT_NEAR)) {
        return 1.0f;
    }
    if (dist_sq >= (float)(RENDER_FADEOUT_FAR * RENDER_FADEOUT_FAR)) {
        return 0.0f;
    }
    const float t = ((float)RENDER_FADEOUT_FAR - sqrtf(dist_sq)) / (float)(RENDER_FADEOUT_FAR - RENDER_FADEOUT_NEAR);
    return t * t * (3.0f - 2.0f * t);
}

static void push_tri(const vertex_t* verts, const texture_t* tex) {
    corner_t in[3];
    stats.pushed++;
    const rgba_t c0 = verts[0].color, c1 = verts[1].color, c2 = verts[2].color;
    if (c0.a == 0 && c1.a == 0 && c2.a == 0) {
        return;
    }
    bool gouraud = memcmp(&c0, &c1, sizeof(c0)) != 0 || memcmp(&c0, &c2, sizeof(c0)) != 0;

    if (is_2d) {
        for (int i = 0; i < 3; i++) {
            in[i] = (corner_t){verts[i].pos.x,
                               verts[i].pos.y,
                               1.0f,
                               verts[i].uv.x,
                               verts[i].uv.y,
                               {verts[i].color.r, verts[i].color.g, verts[i].color.b, verts[i].color.a}};
        }
        add_tri(&in[0], &in[1], &in[2], tex, gouraud);
        return;
    }

    const float* m = mvp_mat.m;
    for (int i = 0; i < 3; i++) {
        const vec3_t p = verts[i].pos;
        in[i].x        = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12];
        in[i].y        = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
        in[i].w        = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
    }
    // Outside the view on one side, or behind.
    if ((in[0].w < NEAR_PLANE && in[1].w < NEAR_PLANE && in[2].w < NEAR_PLANE)) {
        return;
    }
    const float ox = screen_offset.x, oy = screen_offset.y;
    const float r = 1.0f - ox, l = 1.0f + ox, t = 1.0f - oy, b = 1.0f + oy;
    if ((in[0].x > r * in[0].w && in[1].x > r * in[1].w && in[2].x > r * in[2].w) ||
        (in[0].x < -l * in[0].w && in[1].x < -l * in[1].w && in[2].x < -l * in[2].w) ||
        (in[0].y > t * in[0].w && in[1].y > t * in[1].w && in[2].y > t * in[2].w) ||
        (in[0].y < -b * in[0].w && in[1].y < -b * in[1].w && in[2].y < -b * in[2].w)) {
        return;
    }

    float visible = 0.0f;
    for (int i = 0; i < 3; i++) {
        const float  ex = in[i].x * inv_fx, ey = in[i].y * inv_fy;
        const float  f = fade(ex * ex + ey * ey + in[i].w * in[i].w);
        const rgba_t c = verts[i].color;
        in[i].u        = verts[i].uv.x;
        in[i].v        = verts[i].uv.y;
        in[i].c[0]     = c.r;
        in[i].c[1]     = c.g;
        in[i].c[2]     = c.b;
        in[i].c[3]     = (float)c.a * f;
        visible += in[i].c[3];
        gouraud = gouraud || f < 1.0f;
    }
    if (visible <= 0.0f) {
        return;
    }

    corner_t out[4];
    int      n = 0;
    for (int i = 0; i < 3; i++) {
        const corner_t* from = &in[i];
        const corner_t* to   = &in[i == 2 ? 0 : i + 1];
        const bool      from_in = from->w >= NEAR_PLANE, to_in = to->w >= NEAR_PLANE;
        if (from_in) {
            out[n++] = *from;
        }
        if (from_in != to_in) {
            between(from, to, &out[n++]);
        }
    }
    for (int i = 0; i < n; i++) {
        to_screen(&out[i]);
    }
    add_tri(&out[0], &out[1], &out[2], tex, gouraud);
    if (n == 4) {
        add_tri(&out[0], &out[2], &out[3], tex, gouraud);
    }
}

void render_push_tris(tris_t tris, uint16_t texture_index) {
    error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
    push_tri(tris.vertices, &textures[texture_index]);
}

static void push_quad(vertex_t v[4], const texture_t* tex) {
    push_tri(v, tex);
    const vertex_t second[3] = {v[2], v[1], v[3]};
    push_tri(second, tex);
}

void render_push_sprite(vec3_t pos, vec2i_t size, rgba_t color, uint16_t texture_index) {
    error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
    const texture_t* t = &textures[texture_index];
    const float      x = (float)size.x * 0.5f, y = (float)size.y * 0.5f;
    const float      tw = (float)t->size.x, th = (float)t->size.y;
    vertex_t         v[4] = {
        {.pos = vec3_add(pos, vec3_transform(vec3(-x, -y, 0), &sprite_mat)), .uv = {0, 0}, .color = color},
        {.pos = vec3_add(pos, vec3_transform(vec3(x, -y, 0), &sprite_mat)), .uv = {tw, 0}, .color = color},
        {.pos = vec3_add(pos, vec3_transform(vec3(-x, y, 0), &sprite_mat)), .uv = {0, th}, .color = color},
        {.pos = vec3_add(pos, vec3_transform(vec3(x, y, 0), &sprite_mat)), .uv = {tw, th}, .color = color},
    };
    push_quad(v, t);
}

void render_push_2d(vec2i_t pos, vec2i_t size, rgba_t color, uint16_t texture_index) {
    render_push_2d_tile(pos, vec2i(0, 0), render_texture_size(texture_index), size, color, texture_index);
}

void render_push_2d_tile(vec2i_t pos, vec2i_t uv_offset, vec2i_t uv_size, vec2i_t size, rgba_t color,
                         uint16_t texture_index) {
    error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
    const float x0 = pos.x, y0 = pos.y, x1 = pos.x + size.x, y1 = pos.y + size.y;
    const float u0 = uv_offset.x, v0 = uv_offset.y, u1 = uv_offset.x + uv_size.x, v1 = uv_offset.y + uv_size.y;
    vertex_t    v[4] = {
        {.pos = {x0, y0, 0}, .uv = {u0, v0}, .color = color},
        {.pos = {x0, y1, 0}, .uv = {u0, v1}, .color = color},
        {.pos = {x1, y0, 0}, .uv = {u1, v0}, .color = color},
        {.pos = {x1, y1, 0}, .uv = {u1, v1}, .color = color},
    };
    push_quad(v, &textures[texture_index]);
}

// Textures ------------------------------------------------------------------

static void convert_texels(uint16_t* out, const rgba_t* in, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const rgba_t c = in[i];
        out[i] = (uint16_t)((c.a ? TEXEL_SOLID : 0) | (c.r >> 3) << 10 | (c.g >> 3) << 5 | c.b >> 3);
    }
}

uint16_t render_texture_create(uint32_t width, uint32_t height, rgba_t* pixels) {
    error_if(textures_len >= TEXTURES_MAX, "TEXTURES_MAX reached");
    texture_t* t = &textures[textures_len];
    t->size      = vec2i(width, height);
    // An empty image still gets a texel to read.
    const size_t n = (size_t)width * height;
    t->pixels      = mem_bump((uint32_t)((n ? n : 1) * sizeof(uint16_t)));
    convert_texels(t->pixels, pixels, n);
    return (uint16_t)textures_len++;
}

vec2i_t render_texture_size(uint16_t texture_index) {
    error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
    return textures[texture_index].size;
}

void render_texture_replace_pixels(int16_t texture_index, rgba_t* pixels) {
    error_if(texture_index < 0 || (uint32_t)texture_index >= textures_len, "Invalid texture %d", texture_index);
    wo_render_wait_idle();
    const texture_t* t = &textures[texture_index];
    convert_texels(t->pixels, pixels, (size_t)t->size.x * t->size.y);
}

uint16_t render_textures_len(void) {
    return (uint16_t)textures_len;
}

// The game frees the memory of the textures after this (mem_reset()).
void render_textures_reset(uint16_t len) {
    error_if(len > textures_len, "Invalid texture reset len %d >= %d", len, (int)textures_len);
    wo_render_wait_idle();
    textures_len = len;
    if (len == 0) {
        rgba_t white[4] = {rgba(128, 128, 128, 255), rgba(128, 128, 128, 255), rgba(128, 128, 128, 255),
                           rgba(128, 128, 128, 255)};
        RENDER_NO_TEXTURE = render_texture_create(2, 2, white);
    }
}

void render_textures_dump(const char* path) {
    (void)path;
}
