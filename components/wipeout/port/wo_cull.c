// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// Skips objects and pieces of track that cannot be in the picture. The engine
// leaves out only what is behind the camera, and pushes thousands of triangles
// that the renderer then has to reject one at a time.
// These replace the engine's functions with the linker's --wrap.

#include "wo_render.h"

#include "mem.h"
#include "render.h"
#include "system.h"
#include "types.h"
#include "utils.h"
#include "wipeout/object.h"
#include "wipeout/track.h"
#include "wipeout/camera.h"
#include "wipeout/game.h"

// The flame of a ship is longer than the model as loaded, by some 150.
#define MARGIN 512.0f

void track_draw_section(section_t* section);  // not in track.h
void __real_object_draw(Object* object, mat4_t* mat);
void __wrap_object_draw(Object* object, mat4_t* mat);
void __wrap_track_draw(camera_t* camera);

// Sprites stick out of the sphere around the corners.
static float sprite_reach(const Object* object) {
    int size = 0;
    for (int i = 0; i < object->primitives_len; i++) {
        const primitive_t* p = &object->primitives[i];
        if (p->type == PRM_TYPE_SPR) {
            size = max(size, p->u.spr.width + p->u.spr.height);
        }
    }
    return (float)size;
}

void __wrap_object_draw(Object* object, mat4_t* mat) {
    render_set_model_mat(mat);
    const vec3_t center = vec3(0, 0, 0);
    const float  radius = object->radius + MARGIN;
    if (!wo_render_sphere_visible(center, radius) &&
        !wo_render_sphere_visible(center, radius + sprite_reach(object))) {
        return;
    }
    __real_object_draw(object, mat);
}

void __wrap_track_draw(camera_t* camera) {
    (void)camera;
    render_set_model_mat(&mat4_identity());
    for (int32_t i = 0; i < g.track.section_count; i++) {
        section_t* s = &g.track.sections[i];
        if (wo_render_sphere_visible(s->center, s->radius + 16.0f)) {
            track_draw_section(s);
        }
    }
}
