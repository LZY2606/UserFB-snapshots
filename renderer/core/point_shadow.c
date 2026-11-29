#include <float.h>
#include <math.h>
#include <stdlib.h>
#include "macro.h"
#include "point_shadow.h"

#define POINT_SHADOW_NUM_FACES 6
#define POINT_SHADOW_FOVY ((float)PI / 2)

static int is_finite(float value) {
    return value == value && value <= FLT_MAX && value >= -FLT_MAX;
}

/*
 * face axes, see select_cubemap_face() in texture.c
 *
 * for each face the forward vector is the direction of the face center and
 * (right, up) span the image plane, chosen so that the inverse direction
 * (s, t) = (2u - 1, 2v - 1) is:
 *
 *     px: ( 1, -t, -s)    nx: (-1, -t,  s)
 *     py: ( s,  1,  t)    ny: ( s, -1, -t)
 *     pz: ( s, -t,  1)    nz: (-s, -t, -1)
 *
 * a camera looking down -z needs right x up = -forward, so up points along
 * -t of the cubemap convention, which makes screen row v equal the texture
 * row used by point_shadow_visibility().
 */
static const vec3_t FACE_FORWARD[POINT_SHADOW_NUM_FACES] = {
    {+1, 0, 0}, {-1, 0, 0}, {0, +1, 0}, {0, -1, 0}, {0, 0, +1}, {0, 0, -1}
};
static const vec3_t FACE_RIGHT[POINT_SHADOW_NUM_FACES] = {
    {0, 0, -1}, {0, 0, +1}, {+1, 0, 0}, {+1, 0, 0}, {+1, 0, 0}, {-1, 0, 0}
};
static const vec3_t FACE_UP[POINT_SHADOW_NUM_FACES] = {
    {0, -1, 0}, {0, -1, 0}, {0, 0, +1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}
};

/* face selection, same major axis and tie-breaking rule as the cubemap */
static int select_face(vec3_t direction, float *u, float *v) {
    float abs_x = (float)fabs(direction.x);
    float abs_y = (float)fabs(direction.y);
    float abs_z = (float)fabs(direction.z);
    float ma, sc, tc;
    int face;

    if (abs_x > abs_y && abs_x > abs_z) {
        ma = abs_x;
        if (direction.x > 0) {
            face = 0;
            sc = -direction.z;
            tc = -direction.y;
        } else {
            face = 1;
            sc = +direction.z;
            tc = -direction.y;
        }
    } else if (abs_y > abs_z) {
        ma = abs_y;
        if (direction.y > 0) {
            face = 2;
            sc = +direction.x;
            tc = +direction.z;
        } else {
            face = 3;
            sc = +direction.x;
            tc = -direction.z;
        }
    } else {
        ma = abs_z;
        if (direction.z > 0) {
            face = 4;
            sc = +direction.x;
            tc = -direction.y;
        } else {
            face = 5;
            sc = -direction.x;
            tc = -direction.y;
        }
    }

    *u = (sc / ma + 1) / 2;
    *v = (tc / ma + 1) / 2;
    return face;
}

/* inverse of select_face(), without normalization */
static vec3_t face_direction(int face, float u, float v) {
    float s = 2 * u - 1;
    float t = 2 * v - 1;
    switch (face) {
        case 0: return vec3_new(+1, -t, -s);
        case 1: return vec3_new(-1, -t, +s);
        case 2: return vec3_new(+s, +1, +t);
        case 3: return vec3_new(+s, -1, -t);
        case 4: return vec3_new(+s, -t, +1);
        default: return vec3_new(-s, -t, -1);
    }
}

/* length of the axis distance projected onto a (reconstructed) direction */
static float direction_length(int face, float u, float v) {
    vec3_t direction = face_direction(face, u, v);
    float axis;
    if (face < 2) {
        axis = (float)fabs(direction.x);
    } else if (face < 4) {
        axis = (float)fabs(direction.y);
    } else {
        axis = (float)fabs(direction.z);
    }
    return vec3_length(direction) / axis;
}

/* configuration */

int point_shadow_configure(point_shadow_t **shadow, vec3_t position,
                           float near, float far, int size, float bias) {
    point_shadow_t *new_shadow;
    int i;

    if (size == 0) {
        point_shadow_release(*shadow);
        *shadow = NULL;
        return 1;
    }
    if (size < 0) {
        return 0;
    }
    if (!is_finite(position.x) || !is_finite(position.y) ||
        !is_finite(position.z) || !is_finite(near) || !is_finite(far) ||
        !is_finite(bias)) {
        return 0;
    }
    if (!(near > 0) || !(far > near) || !(bias >= 0)) {
        return 0;
    }

    new_shadow = (point_shadow_t*)malloc(sizeof(point_shadow_t));
    new_shadow->position = position;
    new_shadow->near = near;
    new_shadow->far = far;
    new_shadow->bias = bias;
    for (i = 0; i < POINT_SHADOW_NUM_FACES; i++) {
        /* every face owns its depth buffer and starts fully clear */
        new_shadow->faces[i] = framebuffer_create(size, size);
        framebuffer_clear_depth(new_shadow->faces[i], 1);
    }

    point_shadow_release(*shadow);
    *shadow = new_shadow;
    return 1;
}

void point_shadow_release(point_shadow_t *shadow) {
    int i;
    if (shadow) {
        for (i = 0; i < POINT_SHADOW_NUM_FACES; i++) {
            if (shadow->faces[i]) {
                framebuffer_release(shadow->faces[i]);
            }
        }
        free(shadow);
    }
}

/* capture matrices */

mat4_t point_shadow_face_view_matrix(point_shadow_t *shadow, int face) {
    /*
     * build the view matrix straight from the face basis so that the capture
     * and the sampling mapping stay paired.  the camera looks down -z, so the
     * rows are (right, up, -forward), with right x up == -forward.
     */
    vec3_t right = FACE_RIGHT[face];
    vec3_t up = FACE_UP[face];
    vec3_t back = vec3_negate(FACE_FORWARD[face]);
    vec3_t eye = shadow->position;
    mat4_t m = mat4_identity();

    m.m[0][0] = right.x;
    m.m[0][1] = right.y;
    m.m[0][2] = right.z;
    m.m[1][0] = up.x;
    m.m[1][1] = up.y;
    m.m[1][2] = up.z;
    m.m[2][0] = back.x;
    m.m[2][1] = back.y;
    m.m[2][2] = back.z;

    m.m[0][3] = -vec3_dot(right, eye);
    m.m[1][3] = -vec3_dot(up, eye);
    m.m[2][3] = -vec3_dot(back, eye);
    return m;
}

mat4_t point_shadow_face_proj_matrix(point_shadow_t *shadow) {
    return mat4_perspective(POINT_SHADOW_FOVY, 1, shadow->near, shadow->far);
}

mat4_t point_shadow_face_vp_matrix(point_shadow_t *shadow, int face) {
    return mat4_mul_mat4(point_shadow_face_proj_matrix(shadow),
                         point_shadow_face_view_matrix(shadow, face));
}

/* sampling */

static int texel_index(int x, int y, int size) {
    x = x < 0 ? 0 : (x >= size ? size - 1 : x);
    y = y < 0 ? 0 : (y >= size ? size - 1 : y);
    return y * size + x;
}

static int is_occluded(const point_shadow_t *shadow, int face, float u,
                       float v, float receiver_distance) {
    framebuffer_t *framebuffer = shadow->faces[face];
    int size = framebuffer->width;
    int x = (int)floor(u * size);
    int y = (int)floor(v * size);
    float d = framebuffer->depth_buffer[texel_index(x, y, size)];
    if (d >= 1) {
        return 0;
    } else {
        /*
         * undo the [0, 1] perspective depth written by the rasterizer to get
         * the distance along the light's view axis
         */
        float axis_distance = shadow->near * shadow->far /
            (shadow->far - d * (shadow->far - shadow->near));
        float texel_u = ((float)x + 0.5f) / (float)size;
        float texel_v = ((float)y + 0.5f) / (float)size;
        float ratio = direction_length(face, texel_u, texel_v);
        float occluder_distance = axis_distance * ratio;
        return receiver_distance > occluder_distance + shadow->bias;
    }
}

static int tap_occluded(const point_shadow_t *shadow, int face, float u,
                        float v, float receiver_distance) {
    if (u < 0 || u >= 1 || v < 0 || v >= 1) {
        /*
         * remap the out-of-face tap through the cubemap convention: the
         * in-face direction picks the neighbouring face and its local u/v
         */
        int other;
        vec3_t direction = face_direction(face, u, v);
        other = select_face(direction, &u, &v);
        return is_occluded(shadow, other, u, v, receiver_distance);
    } else {
        return is_occluded(shadow, face, u, v, receiver_distance);
    }
}

float point_shadow_visibility(const point_shadow_t *shadow,
                              vec3_t world_position) {
    vec3_t delta;
    float axis_distance;
    int face, x, y;
    float u, v;
    int visible = 0;
    int num_taps = 9;

    if (shadow == NULL || shadow->faces[0] == NULL) {
        return 1;
    }

    delta = vec3_sub(world_position, shadow->position);
    axis_distance = float_max(float_max((float)fabs(delta.x),
                                       (float)fabs(delta.y)),
                              (float)fabs(delta.z));
    if (axis_distance < shadow->near || axis_distance > shadow->far) {
        return 1;
    }
    if (delta.x == 0 && delta.y == 0 && delta.z == 0) {
        return 1;
    }

    face = select_face(delta, &u, &v);
    {
        float receiver_distance = vec3_length(delta);
        float texel = 1 / (float)shadow->faces[face]->width;
        for (y = -1; y <= 1; y++) {
            for (x = -1; x <= 1; x++) {
                float tap_u = u + x * texel;
                float tap_v = v + y * texel;
                if (!tap_occluded(shadow, face, tap_u, tap_v,
                                  receiver_distance)) {
                    visible += 1;
                }
            }
        }
    }
    return (float)visible / (float)num_taps;
}
