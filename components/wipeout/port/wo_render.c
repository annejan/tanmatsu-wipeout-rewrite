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
// Perspective is exact at the ends of a piece of a line, and linear in between.
// A piece is as long as the error allows: half a texel (piece_length()).
#define PIECE_MIN 16
#define PIECE_MAX 256

#define TEXEL_SOLID 0x8000u

// Each texture has smaller copies behind it, as in the GL renderer: half the
// size, a quarter and an eighth. Far away they flicker less, and the pixels of a
// line read texels that are next to each other in PSRAM.
#define LEVELS 4

#ifdef WO_RELEASE
#define BENCH(x) 0
#else
#define BENCH(x) (x)
#endif
// For wo_render_bench(): what to leave out.
static bool bench_no_levels, bench_no_memory, bench_sky_first, bench_no_pixels;

typedef struct {
    vec2i_t   size;
    uint16_t* pixels;  // bit 15 solid, then 5 bits each of red, green, blue
    bool      holes;   // some texels are not solid
    bool      levels;  // the smaller copies are there
} texture_t;

// Z_EMPTY: only where no depth is written yet. See draw_band().
enum { Z_OFF, Z_TEST, Z_TEST_WRITE, Z_EMPTY, Z_MODES };
enum { MIX_SOLID, MIX_ALPHA, MIX_ADD, MIXES };
// How a texel gets its colour. GREY: one colour, the same in red, green and
// blue, a multiple of 4 and at most 128. LOW: at most 128 (1.0), so nothing can
// overflow. SOFT: a colour for each corner.
enum { SHADE_GREY, SHADE_FLAT_LOW, SHADE_FLAT, SHADE_SOFT_LOW, SHADE_SOFT, SHADES };

// A triangle, ready to draw. Values over the screen are planes: the value at
// the reference point (ax, ay) and its steps in x and y.
typedef struct {
    int16_t         y0, y1, y2;  // first line, first line of the lower part, line after the last
    uint8_t         shade, zmode, mix;
    bool            holes, levels, long_left;
    bool            affine;  // u, v and c are not divided by w: draw_affine()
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

// n pixels, at most PIECE_MAX. The constant arguments make one function for each
// kind of triangle. holes: the texture has texels that are not drawn.
static inline __attribute__((always_inline)) void draw_span(uint16_t* restrict out, int32_t* restrict zbuf,
                                                            const span_t* s, int n, const int shade, const int zmode,
                                                            const int mix, const bool holes) {
    const bool      gouraud = shade >= SHADE_SOFT_LOW;
    int32_t         u = s->u, v = s->v, z = s->z;
    int32_t         r = s->c[0], g = s->c[1], b = s->c[2], a = s->c[3];
    const int32_t   du = s->du, dv = s->dv, dz = s->dz;
    const uint16_t* texels = s->texels;
    const int32_t   tw     = s->tw;
    uint32_t        cr = (uint32_t)r >> 16, cg = (uint32_t)g >> 16, cb = (uint32_t)b >> 16;
    int32_t         ca   = a >> 19;
    const uint32_t  grey = cr >> 2;

    for (const uint16_t* const end = out + n; out != end; out++) {
        if (zmode == Z_EMPTY && *zbuf != 0) {
            // Most of the sky is behind something: step over it.
            const int32_t* const from = zbuf;
            do {
                zbuf++;
                out++;
            } while (out != end && *zbuf != 0);
            if (out == end) {
                return;
            }
            const int32_t skipped = (int32_t)(zbuf - from);
            u += du * skipped;
            v += dv * skipped;
            if (gouraud) {
                r += s->dc[0] * skipped;
                g += s->dc[1] * skipped;
                b += s->dc[2] * skipped;
            }
        }
        if (zmode == Z_OFF || zmode == Z_EMPTY || z >= *zbuf) {
            const uint32_t t = texels[(v >> 16) * tw + (u >> 16)];
            if (!holes || (t & TEXEL_SOLID)) {
                if (gouraud) {
                    cr = (uint32_t)r >> 16;
                    cg = (uint32_t)g >> 16;
                    cb = (uint32_t)b >> 16;
                    ca = a >> 19;
                }
                if (mix == MIX_SOLID && shade == SHADE_GREY) {
                    // The three channels apart in one word, and one product.
                    const uint32_t p = ((t | t << 16) & 0x03e07c1fu) * grey;
                    *out             = (uint16_t)((p >> 4 & 0xf800u) | (p >> 20 & 0x07e0u) | (p >> 5 & 0x1fu));
                } else if (mix == MIX_SOLID && (shade == SHADE_FLAT_LOW || shade == SHADE_SOFT_LOW)) {
                    *out = (uint16_t)(((t & 0x7c00u) * cr >> 6 & 0xf800u) | ((t & 0x03e0u) * cg >> 6 & 0x07e0u) |
                                      (t & 0x1fu) * cb >> 7);
                } else {
                    int32_t pr = (int32_t)((t >> 10 & 31) * cr >> 7);
                    int32_t pg = (int32_t)((t >> 5 & 31) * cg >> 6);
                    int32_t pb = (int32_t)((t & 31) * cb >> 7);
                    pr         = pr > 31 ? 31 : pr;
                    pg         = pg > 63 ? 63 : pg;
                    pb         = pb > 31 ? 31 : pb;
                    if (mix == MIX_SOLID) {
                        *out = (uint16_t)(pr << 11 | pg << 5 | pb);
                    } else {
                        const int32_t old = *out;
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
                        *out = (uint16_t)(or << 11 | og << 5 | ob);
                    }
                }
                if (zmode == Z_TEST_WRITE) {
                    *zbuf = z;
                }
            }
        }
        zbuf++;
        u += du;
        v += dv;
        if (zmode != Z_OFF && zmode != Z_EMPTY) {
            z += dz;
        }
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

#define SPAN_NAME(shade, zmode, mix, holes) span_##shade##_##zmode##_##mix##_##holes
#define SPAN_FN(shade, zmode, mix, holes)                                                               \
    static void SPAN_NAME(shade, zmode, mix, holes)(uint16_t* restrict out, int32_t* restrict zbuf,     \
                                                    const span_t* s, int n) {                           \
        draw_span(out, zbuf, s, n, SHADE_##shade, Z_##zmode, MIX_##mix, holes);                         \
    }
// Mixed triangles are few: they have the general shades only.
#define SPAN_FNS(zmode, holes)            \
    SPAN_FN(GREY, zmode, SOLID, holes)     \
    SPAN_FN(FLAT_LOW, zmode, SOLID, holes) \
    SPAN_FN(FLAT, zmode, SOLID, holes)     \
    SPAN_FN(SOFT_LOW, zmode, SOLID, holes) \
    SPAN_FN(SOFT, zmode, SOLID, holes)     \
    SPAN_FN(FLAT, zmode, ALPHA, holes)     \
    SPAN_FN(SOFT, zmode, ALPHA, holes)     \
    SPAN_FN(FLAT, zmode, ADD, holes)       \
    SPAN_FN(SOFT, zmode, ADD, holes)
SPAN_FNS(OFF, 0)
SPAN_FNS(OFF, 1)
SPAN_FNS(TEST, 0)
SPAN_FNS(TEST, 1)
SPAN_FNS(TEST_WRITE, 0)
SPAN_FNS(TEST_WRITE, 1)
SPAN_FNS(EMPTY, 0)
SPAN_FNS(EMPTY, 1)

#define SPAN_MIXED(zmode, mix, holes)                                                                              \
    {                                                                                                              \
        SPAN_NAME(FLAT, zmode, mix, holes), SPAN_NAME(FLAT, zmode, mix, holes), SPAN_NAME(FLAT, zmode, mix, holes), \
            SPAN_NAME(SOFT, zmode, mix, holes), SPAN_NAME(SOFT, zmode, mix, holes)                                 \
    }
#define SPAN_ROW(zmode, holes)                                                                        \
    {                                                                                                 \
        {SPAN_NAME(GREY, zmode, SOLID, holes), SPAN_NAME(FLAT_LOW, zmode, SOLID, holes),              \
         SPAN_NAME(FLAT, zmode, SOLID, holes), SPAN_NAME(SOFT_LOW, zmode, SOLID, holes),              \
         SPAN_NAME(SOFT, zmode, SOLID, holes)},                                                       \
            SPAN_MIXED(zmode, ALPHA, holes), SPAN_MIXED(zmode, ADD, holes)                            \
    }
static const span_fn span_functions[Z_MODES][2][MIXES][SHADES] = {
    {SPAN_ROW(OFF, 0), SPAN_ROW(OFF, 1)},
    {SPAN_ROW(TEST, 0), SPAN_ROW(TEST, 1)},
    {SPAN_ROW(TEST_WRITE, 0), SPAN_ROW(TEST_WRITE, 1)},
    {SPAN_ROW(EMPTY, 0), SPAN_ROW(EMPTY, 1)},
};

// 2^24 / n, filled by render_init().
static int32_t part_of[PIECE_MAX + 1];

static inline int32_t step_of(int32_t from, int32_t to, int n) {
    return (int32_t)((int64_t)(to - from) * part_of[n] >> 24);
}

// The linear middle of n pixels is off by n * n / 4 * (texels a pixel) *
// (change of 1 / w in a pixel, relative). With the right copy of the texture
// there are at most 1.4 texels a pixel.
static inline int piece_length(float qx, float q0, float q1) {
    const float change = fabsf(qx), q = q0 < q1 ? q0 : q1;
    if (change * (32.0f * 32.0f) > q * 1.4f) {
        return PIECE_MIN;
    }
    if (change * (64.0f * 64.0f) > q * 1.4f) {
        return 32;
    }
    if (change * (128.0f * 128.0f) > q * 1.4f) {
        return 64;
    }
    return change * (256.0f * 256.0f) > q * 1.4f ? 128 : PIECE_MAX;
}

static void no_pixels(uint16_t* restrict out, int32_t* restrict zbuf, const span_t* s, int n) {
    (void)out, (void)zbuf, (void)s, (void)n;
}

static inline int32_t magnitude(int32_t v) {
    return v < 0 ? -v : v;
}

// The copy of the texture for this many texels a pixel: 1.4, 2.8 and 5.7 are
// half way between two sizes.
static inline int level_for(const tri_t* t, int32_t du, int32_t dv) {
    const int32_t au = magnitude(du), av = magnitude(dv);
    const int32_t texels_per_pixel = au > av ? au : av;
    if (texels_per_pixel <= 92682 || !t->levels || BENCH(bench_no_levels)) {
        return 0;
    }
    return texels_per_pixel > 370728 ? 3 : (texels_per_pixel > 185364 ? 2 : 1);
}

static inline void use_level(span_t* s, const tri_t* t, int level) {
    const uint16_t* texels = t->texels;
    int             w = t->tw, h = t->th;
    for (int i = 0; i < level; i++) {  // the sizes are rounded up
        texels += w * h;
        w = (w + 1) >> 1;
        h = (h + 1) >> 1;
    }
    s->texels = texels;
    s->tw     = w;
    if (BENCH(bench_no_memory)) {
        static uint16_t line[1024] = {TEXEL_SOLID};  // in internal RAM
        s->texels = line;
        s->tw     = 0;
    }
}

// The pixels of a line. False when there are none.
static inline bool line_of(const tri_t* t, int y, int width, int32_t* x, int32_t* end) {
    const int   part = y >= t->y1;
    const float xl   = t->xl + t->dxl * (float)(y - t->y0);
    const float xs   = t->xs[part] + t->dxs[part] * (float)(y - (part ? t->y1 : t->y0));
    const int32_t from = first_pixel(t->long_left ? xl : xs), to = first_pixel(t->long_left ? xs : xl);
    *x   = from < 0 ? 0 : from;
    *end = to > width ? width : to;
    return *x < *end;
}

// A value that is linear on the screen, 16.16.
typedef struct {
    int32_t at;      // the middle of pixel 0, 0: may be far outside the range, and wrap
    int32_t dx, dy;  // for a pixel
    int32_t limit;   // all pixels have to be in 0 to this
} linear_t;

// A sliver can have any slope: keep the integer in range.
static inline int32_t step_from(float v) {
    return (int32_t)clampf(v * 65536.0f, -1e9f, 1e9f);
}

// Wraps on purpose: only the values inside the triangle count.
static inline int32_t linear_at(const linear_t* l, int32_t x, int32_t y) {
    return (int32_t)((uint32_t)l->at + (uint32_t)l->dx * (uint32_t)x + (uint32_t)l->dy * (uint32_t)y);
}

static inline linear_t linear_from(const tri_t* t, float v, float vx, float vy, int32_t limit) {
    linear_t l = {0, step_from(vx), step_from(vy), limit};
    // Exact at the pixel nearest to the corner that the plane starts from.
    const int32_t x = (int32_t)t->ax, y = (int32_t)t->ay;
    const float   near = v + vx * ((float)x + 0.5f - t->ax) + vy * ((float)y + 0.5f - t->ay);
    l.at = (int32_t)((uint32_t)step_from(near) - (uint32_t)l.dx * (uint32_t)x - (uint32_t)l.dy * (uint32_t)y);
    return l;
}

// The first of the n values of a line, and the step. Rounding can put the first
// or the last one just outside the range.
static inline int32_t line_start(const linear_t* l, int32_t x, int32_t y, int n, int32_t* step) {
    int32_t       from = linear_at(l, x, y);
    const int64_t to   = from + (int64_t)l->dx * (n - 1);
    *step              = l->dx;
    if (__builtin_expect((uint32_t)from > (uint32_t)l->limit || to < 0 || to > l->limit, 0)) {
        const int32_t last = to < 0 ? 0 : (to > l->limit ? l->limit : (int32_t)to);
        from               = from < 0 ? 0 : (from > l->limit ? l->limit : from);
        *step              = n > 1 ? (last - from) / (n - 1) : 0;
    }
    return from;
}

static void draw_affine(const tri_t* t, span_fn draw, int y_from, int y_to, int band_y0, int width,
                        const band_memory_t* mem) {
    const bool    gouraud = t->shade >= SHADE_SOFT_LOW;
    const linear_t u = linear_from(t, t->u, t->ux, t->uy, t->tw * 65536 - 1);
    const linear_t v = linear_from(t, t->v, t->vx, t->vy, t->th * 65536 - 1);
    const int      level    = level_for(t, u.dx, v.dx);
    const int      channels = !gouraud ? 0 : (t->mix == MIX_SOLID ? 3 : 4);
    linear_t       c[4];
    span_t         s;
    use_level(&s, t, level);
    s.dz = (int32_t)clampf(t->qx * t->depth_scale, -2e9f, 2e9f);
    for (int i = 0; i < 4; i++) {
        s.c[i]  = (int32_t)(t->c[i] * 65536.0f);
        s.dc[i] = 0;
    }
    for (int i = 0; i < channels; i++) {
        c[i] = linear_from(t, t->c[i], t->cx[i], t->cy[i], 255 * 65536);
    }
    for (int y = y_from; y < y_to; y++) {
        int32_t x, end;
        if (!line_of(t, y, width, &x, &end)) {
            continue;
        }
        const int   n  = end - x;
        const float dy = (float)y + 0.5f - t->ay, dx = (float)x + 0.5f - t->ax;
        s.z = (int32_t)clampf((t->q + t->qy * dy + t->qx * dx) * t->depth_scale, 0.0f, 2147483000.0f);
        s.u = line_start(&u, x, y, n, &s.du) >> level;
        s.v = line_start(&v, x, y, n, &s.dv) >> level;
        s.du >>= level;
        s.dv >>= level;
        for (int i = 0; i < channels; i++) {
            s.c[i] = line_start(&c[i], x, y, n, &s.dc[i]);
        }
        const size_t at = (size_t)(y - band_y0) * width + x;
        draw(mem->color + at, mem->depth + at, &s, n);
    }
}

static void draw_tri(const tri_t* t, int zmode, int band_y0, int band_y1, int width, const band_memory_t* mem) {
    const int     y_from  = t->y0 > band_y0 ? t->y0 : band_y0;
    const int     y_to    = t->y2 < band_y1 ? t->y2 : band_y1;
    const bool    gouraud = t->shade >= SHADE_SOFT_LOW;
    const span_fn draw =
        BENCH(bench_no_pixels) ? no_pixels : span_functions[zmode][t->holes][t->mix][t->shade];
    if (t->affine) {
        draw_affine(t, draw, y_from, y_to, band_y0, width, mem);
        return;
    }
    const float   u_max   = (float)t->tw * 65536.0f - 1.0f;
    const float   v_max   = (float)t->th * 65536.0f - 1.0f;

    const int channels   = t->mix == MIX_SOLID ? 3 : 4;
    int       used_level = -1;
    span_t s;
    for (int i = 0; i < 4; i++) {
        s.c[i]  = (int32_t)(t->c[i] * 65536.0f);
        s.dc[i] = 0;
    }

    s.dz = (int32_t)clampf(t->qx * t->depth_scale, -2e9f, 2e9f);

    for (int y = y_from; y < y_to; y++) {
        int32_t x, end;
        if (!line_of(t, y, width, &x, &end)) {
            continue;
        }

        uint16_t* out  = mem->color + (y - band_y0) * width;
        int32_t*  zbuf = mem->depth + (y - band_y0) * width;
        if (zmode == Z_EMPTY) {  // the sky: only what can be seen of it
            while (x < end && zbuf[x] != 0) {
                x++;
            }
            while (x < end && zbuf[end - 1] != 0) {
                end--;
            }
            if (x >= end) {
                continue;
            }
        }

        const float dy = (float)y + 0.5f - t->ay;
        float       dx = (float)x + 0.5f - t->ax;
        // Values at the start of the line.
        const float ql = t->q + t->qy * dy, ul = t->u + t->uy * dy, vl = t->v + t->vy * dy;
        float       q  = ql + t->qx * dx;
        q              = q < 1e-6f ? 1e-6f : q;
        float   w      = 65536.0f / q;
        int32_t u0     = (int32_t)clampf((ul + t->ux * dx) * w, 0.0f, u_max);
        int32_t v0     = (int32_t)clampf((vl + t->vx * dx) * w, 0.0f, v_max);
        int32_t c0[4];
        if (gouraud) {
            for (int i = 0; i < channels; i++) {
                c0[i] = (int32_t)clampf((t->c[i] + t->cy[i] * dy + t->cx[i] * dx) * w, 0.0f, 255.0f * 65536.0f);
            }
        }

        const int longest = end - x <= PIECE_MIN ? PIECE_MIN : piece_length(t->qx, q, q + t->qx * (float)(end - x));
        while (x < end) {
            const int n = end - x < longest ? end - x : longest;
            // The values n pixels on: the last piece ends on its own last
            // pixel, so that nothing is read outside the triangle.
            const int reach = n == end - x ? n - 1 : n;
            s.z = (int32_t)clampf(q * t->depth_scale, 0.0f, 2147483000.0f);  // 1 / w is linear
            dx += (float)reach;
            q = ql + t->qx * dx;
            q = q < 1e-6f ? 1e-6f : q;
            w = 65536.0f / q;
            const int32_t u1 = (int32_t)clampf((ul + t->ux * dx) * w, 0.0f, u_max);
            const int32_t v1 = (int32_t)clampf((vl + t->vx * dx) * w, 0.0f, v_max);
            s.u              = u0;
            s.v              = v0;
            s.du             = step_of(u0, u1, reach);
            s.dv             = step_of(v0, v1, reach);
            const int level = level_for(t, s.du, s.dv);
            if (level != used_level) {
                use_level(&s, t, level);
                used_level = level;
            }
            s.u >>= level;
            s.v >>= level;
            s.du >>= level;
            s.dv >>= level;
            if (gouraud) {
                for (int i = 0; i < channels; i++) {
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
            x += n;
        }
    }
}

static inline bool is_backdrop(const tri_t* t) {
    return t->zmode == Z_TEST && t->mix == MIX_SOLID;
}

// The sky comes first, fills the screen and writes no depth: most of it is
// painted over. So what comes after it goes first, up to the first triangle that
// needs to see the sky behind it, and then the sky where there is no depth yet.
// The picture is the same.
static void draw_band(const job_t* job, int band, int y0, int y1, const band_memory_t* mem) {
    const uint16_t*       at   = job->band_tris + job->band_start[band];
    const uint16_t* const end  = job->band_tris + job->band_start[band + 1];
    const uint16_t* const sky  = at;
    const tri_t* const    tris = job->tris;
    while (at != end && is_backdrop(&tris[*at]) && !BENCH(bench_sky_first)) {
        at++;
    }
    const uint16_t* const sky_end = at;
    for (; at != end && tris[*at].zmode == Z_TEST_WRITE && tris[*at].mix == MIX_SOLID; at++) {
        draw_tri(&tris[*at], Z_TEST_WRITE, y0, y1, job->width, mem);
    }
    for (const uint16_t* i = sky; i != sky_end; i++) {
        draw_tri(&tris[*i], Z_EMPTY, y0, y1, job->width, mem);
    }
    for (; at != end; at++) {
        draw_tri(&tris[*at], tris[*at].zmode, y0, y1, job->width, mem);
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
        draw_band(job, band, y0, y1, mem);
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
    for (int i = 1; i <= PIECE_MAX; i++) {
        part_of[i] = (1 << 24) / i;
    }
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

// Can a triangle inside this sphere be in the picture? In the space of the model
// matrix, which must not scale.
bool wo_render_sphere_visible(vec3_t center, float radius) {
    const float* m = mvp_mat.m;
    const float  x = m[0] * center.x + m[4] * center.y + m[8] * center.z + m[12];
    const float  y = m[1] * center.x + m[5] * center.y + m[9] * center.z + m[13];
    const float  w = m[3] * center.x + m[7] * center.y + m[11] * center.z + m[15];
    if (w + radius < NEAR_PLANE) {
        return false;
    }
    const float ex = x * inv_fx, ey = y * inv_fy, far = (float)RENDER_FADEOUT_FAR + radius;
    if (ex * ex + ey * ey + w * w > far * far) {
        return false;
    }
    // The distance to the sides of the view, times the length of their normals.
    const float fx = 1.0f / inv_fx, fy = 1.0f / inv_fy;
    const float r = 1.0f - screen_offset.x, l = 1.0f + screen_offset.x;
    const float t = 1.0f - screen_offset.y, b = 1.0f + screen_offset.y;
    return x - r * w <= radius * sqrtf(fx * fx + r * r) && -x - l * w <= radius * sqrtf(fx * fx + l * l) &&
           y - t * w <= radius * sqrtf(fy * fy + t * t) && -y - b * w <= radius * sqrtf(fy * fy + b * b);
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
    // Linear on the screen when the error stays under half a texel, see
    // piece_length(): most triangles are small, and a division for each of their
    // lines is most of the work.
    const float q_min = min(a->w, min(b->w, c->w)), q_max = max(a->w, max(b->w, c->w));
    const float size  = max(max_x - min_x, low->y - top->y);
    t->affine         = size <= (float)PIECE_MAX && size * (q_max - q_min) <= 1.4f * q_min;
    const float wa = t->affine ? 1.0f : a->w, wb = t->affine ? 1.0f : b->w, wc = t->affine ? 1.0f : c->w;
    plane(d1x, d1y, d2x, d2y, inv, a->u * wa, b->u * wb, c->u * wc, &t->u, &t->ux, &t->uy);
    plane(d1x, d1y, d2x, d2y, inv, a->v * wa, b->v * wb, c->v * wc, &t->v, &t->vx, &t->vy);
    for (int i = 0; i < 4; i++) {
        if (gouraud) {
            plane(d1x, d1y, d2x, d2y, inv, a->c[i] * wa, b->c[i] * wb, c->c[i] * wc, &t->c[i], &t->cx[i], &t->cy[i]);
        } else {
            t->c[i] = a->c[i];
        }
    }
    t->depth_scale = DEPTH_ONE * depth_scale;
    t->texels      = tex->pixels;
    t->tw          = (uint16_t)tex->size.x;
    t->th          = (uint16_t)tex->size.y;

    const bool solid = a->c[3] >= 255.0f && b->c[3] >= 255.0f && c->c[3] >= 255.0f;
    t->mix           = blend_mode == RENDER_BLEND_LIGHTER ? MIX_ADD : (solid ? MIX_SOLID : MIX_ALPHA);
    t->zmode         = !depth_test ? Z_OFF : (depth_write ? Z_TEST_WRITE : Z_TEST);
    t->holes         = tex->holes;
    t->levels        = tex->levels;
    bool dim         = true;  // no channel over 1.0
    for (int i = 0; i < 3; i++) {
        dim = dim && a->c[i] <= 128.0f && b->c[i] <= 128.0f && c->c[i] <= 128.0f;
    }
    if (gouraud) {
        t->shade = dim ? SHADE_SOFT_LOW : SHADE_SOFT;
    } else if (dim && a->c[0] == a->c[1] && a->c[1] == a->c[2] && ((int32_t)a->c[0] & 3) == 0) {
        t->shade = SHADE_GREY;
    } else {
        t->shade = dim ? SHADE_FLAT_LOW : SHADE_FLAT;
    }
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

    // The same test as in add_tri(), before the work for the colours.
    if (cull_backface && in[0].w >= NEAR_PLANE && in[1].w >= NEAR_PLANE && in[2].w >= NEAR_PLANE) {
        corner_t p[3];
        for (int i = 0; i < 3; i++) {
            p[i].x = in[i].x;
            p[i].y = in[i].y;
            p[i].w = in[i].w;
            to_screen(&p[i]);
        }
        if ((p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y) >= 0.0f) {
            return;
        }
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

// Returns whether there are texels that are not drawn.
static bool convert_texels(uint16_t* out, const rgba_t* in, size_t n) {
    uint16_t all = TEXEL_SOLID;
    for (size_t i = 0; i < n; i++) {
        const rgba_t c = in[i];
        out[i] = (uint16_t)((c.a ? TEXEL_SOLID : 0) | (c.r >> 3) << 10 | (c.g >> 3) << 5 | c.b >> 3);
        all &= out[i];
    }
    return all == 0;
}

// Half the size, rounded up. A texel is solid when half of its four are.
static void halve_texels(uint16_t* restrict out, const uint16_t* restrict in, int w, int h) {
    for (int y = 0; y < h; y += 2) {
        const uint16_t* const next = y + 1 < h ? in + w : in;
        for (int x = 0; x < w; x += 2) {
            const int      x1   = x + 1 < w ? x + 1 : x;
            const uint32_t t[4] = {in[x], in[x1], next[x], next[x1]};
            uint32_t       rb = 0, g = 0, n = 0;
            for (int i = 0; i < 4; i++) {
                if (t[i] & TEXEL_SOLID) {
                    rb += (t[i] & 0x7c00u) << 6 | (t[i] & 0x1fu);
                    g += t[i] >> 5 & 31;
                    n++;
                }
            }
            if (n < 2) {
                *out++ = 0;
                continue;
            }
            const uint32_t r = rb >> 16, b = rb & 0xffffu;
            *out++ = (uint16_t)(TEXEL_SOLID | (r + n / 2) / n << 10 | (g + n / 2) / n << 5 | (b + n / 2) / n);
        }
        in += 2 * w;
    }
}

uint16_t render_texture_create(uint32_t width, uint32_t height, rgba_t* pixels) {
    error_if(textures_len >= TEXTURES_MAX, "TEXTURES_MAX reached");
    texture_t* t = &textures[textures_len];
    t->size      = vec2i(width, height);
    const size_t n = (size_t)width * height;
    // Pictures for the whole screen are not for the race.
    t->levels    = width >= 8 && height >= 8 && n <= 256 * 256;
    size_t all   = n ? n : 1;  // an empty image still gets a texel to read
    for (uint32_t i = 1, w = width, h = height; t->levels && i < LEVELS; i++) {
        w = (w + 1) >> 1;
        h = (h + 1) >> 1;
        all += (size_t)w * h;
    }
    t->pixels       = mem_bump((uint32_t)(all * sizeof(uint16_t)));
    t->holes        = convert_texels(t->pixels, pixels, n);
    uint16_t* level = t->pixels;
    for (int i = 1, w = (int)width, h = (int)height; t->levels && i < LEVELS; i++) {
        halve_texels(level + w * h, level, w, h);
        level += w * h;
        w = (w + 1) >> 1;
        h = (h + 1) >> 1;
    }
    return (uint16_t)textures_len++;
}

vec2i_t render_texture_size(uint16_t texture_index) {
    error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
    return textures[texture_index].size;
}

void render_texture_replace_pixels(int16_t texture_index, rgba_t* pixels) {
    error_if(texture_index < 0 || (uint32_t)texture_index >= textures_len, "Invalid texture %d", texture_index);
    wo_render_wait_idle();
    texture_t* t = &textures[texture_index];
    t->holes     = convert_texels(t->pixels, pixels, (size_t)t->size.x * t->size.y);
    t->levels    = false;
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

#ifndef WO_RELEASE
// Draws the last frame again on this core alone, whole and with parts left out.
void wo_render_bench(void (*report)(const char* name, uint32_t cycles, uint32_t instructions, uint32_t triangles)) {
    wo_render_wait_idle();
    job_t* const job = &jobs[building ^ 1];
    static const struct {
        const char* name;
        bool        no_levels, no_memory, sky_first, no_pixels;
    } runs[] = {
        {"as it is", false, false, false, false},
        {"sky first", false, false, true, false},
        {"one texture size", true, false, false, false},
        {"texels from internal RAM", false, true, false, false},
        {"set-up without pixels", false, false, false, true},
    };
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
        bench_no_levels = runs[i].no_levels;
        bench_no_memory = runs[i].no_memory;
        bench_sky_first = runs[i].sky_first;
        bench_no_pixels = runs[i].no_pixels;
        uint32_t cycles, instructions;
        wo_counters(&cycles, &instructions);
        atomic_store(&job->next_band, 0);
        draw_bands(job, &band_memory[0]);
        uint32_t cycles_end, instructions_end;
        wo_counters(&cycles_end, &instructions_end);
        report(runs[i].name, cycles_end - cycles, instructions_end - instructions, job->len);
    }
    bench_no_levels = bench_no_memory = bench_sky_first = bench_no_pixels = false;
    // The picture as it was.
    atomic_store(&job->next_band, 0);
    draw_bands(job, &band_memory[0]);
}
#endif
