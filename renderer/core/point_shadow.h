#ifndef POINT_SHADOW_H
#define POINT_SHADOW_H

#include "graphics.h"
#include "maths.h"

/*
 * omnidirectional point-light shadow map
 *
 * the six depth faces follow the same face order and orientation as the
 * existing cubemap convention: px, nx, py, ny, pz, nz, using the major axis
 * tie-breaking rule of cubemap sampling.  each face stores the ordinary
 * perspective depth in [0, 1] as written by the software rasterizer.
 */
typedef struct {
    vec3_t position;
    float near;
    float far;
    float bias;
    framebuffer_t *faces[6];
} point_shadow_t;

/*
 * allocate a point shadow with six square faces of the given size, or release
 * it when size is zero.  floats must be finite, near > 0, far > near and
 * bias >= 0.  invalid configurations return 0 and leave the shadow untouched.
 */
int point_shadow_configure(point_shadow_t **shadow, vec3_t position,
                           float near, float far, int size, float bias);
void point_shadow_release(point_shadow_t *shadow);

/* light space matrices used by the six capture passes (px .. nz) */
mat4_t point_shadow_face_view_matrix(point_shadow_t *shadow, int face);
mat4_t point_shadow_face_proj_matrix(point_shadow_t *shadow);
mat4_t point_shadow_face_vp_matrix(point_shadow_t *shadow, int face);

/* fraction of nine taps that are not occluded, in [0, 1] */
float point_shadow_visibility(const point_shadow_t *shadow,
                              vec3_t world_position);

#endif
