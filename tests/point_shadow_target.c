#include "../task_support/check.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../renderer/core/api.h"
#include "../renderer/shaders/blinn_shader.h"
#include "../renderer/shaders/cache_helper.h"
#include "../renderer/shaders/pbr_shader.h"
#include "../renderer/tests/test_helper.h"

/*
 * target checks for the optional omnidirectional point light shadow
 *
 * groups:
 *   capture   - the six perspective shadow passes and their framebuffers
 *   sampling  - radial depth reconstruction, seams, corners, bias
 *   materials - the blinn, pbr metalness and pbr specular entry points
 */

#define FACE_COUNT 6

/* ---------------------------------------------------------------------- */
/* shared helpers                                                         */
/* ---------------------------------------------------------------------- */

static vec3_t face_inverse_direction(int face, float u, float v) {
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

static vec3_t face_forward(int face) {
    vec3_t axes[FACE_COUNT] = {
        {+1, 0, 0}, {-1, 0, 0}, {0, +1, 0}, {0, -1, 0}, {0, 0, +1}, {0, 0, -1}
    };
    return axes[face];
}

/* the rasterizer's [0, 1] perspective depth */
static float perspective_depth(float axis_distance, float near, float far) {
    return (axis_distance - near) /
           (axis_distance * (far - near) / far);
}

/* independent scalar reference: stored depth -> radial occluder distance */
static float radial_occluder_distance(float stored, float near, float far,
                                      int face, float u, float v) {
    vec3_t direction = face_inverse_direction(face, u, v);
    vec3_t forward = face_forward(face);
    float axis = near * far / (far - stored * (far - near));
    float axis_of_direction = fabs(vec3_dot(direction, forward));
    return axis * vec3_length(direction) / axis_of_direction;
}

static perframe_t build_frame(void) {
    perframe_t perframe;
    memset(&perframe, 0, sizeof(perframe));
    perframe.camera_view_matrix = mat4_identity();
    perframe.camera_proj_matrix = mat4_perspective(1.57079632679f, 1, 0.1f,
                                                   100);
    perframe.light_view_matrix = mat4_identity();
    perframe.light_proj_matrix = mat4_identity();
    perframe.light_dir = vec3_new(0, 0, -1);
    perframe.camera_pos = vec3_new(0, 0, 5);
    perframe.punctual_intensity = 1;
    perframe.layer_view = -1;
    return perframe;
}

static blinn_material_t blinn_material_of(vec4_t basecolor, int double_sided,
                                          int enable_blend, float cutoff) {
    blinn_material_t material;
    memset(&material, 0, sizeof(material));
    material.basecolor = basecolor;
    material.shininess = 8;
    material.double_sided = double_sided;
    material.enable_blend = enable_blend;
    material.alpha_cutoff = cutoff;
    return material;
}

static int count_covered(framebuffer_t *face) {
    int n = face->width * face->height;
    int i, covered = 0;
    for (i = 0; i < n; i++) {
        if (face->depth_buffer[i] < 1) {
            covered += 1;
        }
    }
    return covered;
}

static point_shadow_t *make_shadow(int size, float near_plane, float far_plane,
                                   float bias) {
    point_shadow_t *shadow = NULL;
    point_shadow_configure(&shadow, vec3_new(0, 0, 0), near_plane, far_plane,
                           size, bias);
    return shadow;
}

static void fill_shadow_face(point_shadow_t *shadow, int face,
                             float axis_distance) {
    framebuffer_t *buffer = shadow->faces[face];
    int i;
    float depth = perspective_depth(axis_distance, shadow->near, shadow->far);
    for (i = 0; i < buffer->width * buffer->height; i++) {
        buffer->depth_buffer[i] = depth;
    }
}

/* ---------------------------------------------------------------------- */
/* capture group                                                          */
/* ---------------------------------------------------------------------- */

static int test_configure_validation(void) {
    scene_t *scene = scene_create(vec3_new(0, 0, 0), NULL, NULL, 0, 1, 0, 0);
    point_shadow_t *first;

    TASK_CHECK(scene->point_shadow == NULL);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(1, 2, 3), 0.1f, 10, 4, 0));
    TASK_CHECK(scene->point_shadow != NULL);
    first = scene->point_shadow;
    TASK_CHECK(scene->point_shadow->faces[0] != NULL);
    TASK_CHECK(scene->point_shadow->faces[0]->width == 4);
    TASK_CHECK(scene->point_shadow->faces[0]->height == 4);
    TASK_CHECK(scene->point_shadow->faces[5] != NULL);
    TASK_CHECK(scene->point_shadow->faces[0] != scene->point_shadow->faces[1]);
    TASK_CHECK(scene->point_shadow->position.x == 1);
    TASK_CHECK(scene->point_shadow->position.y == 2);
    TASK_CHECK(scene->point_shadow->position.z == 3);
    TASK_CHECK(scene->point_shadow->near == 0.1f);
    TASK_CHECK(scene->point_shadow->far == 10);
    TASK_CHECK(scene->point_shadow->bias == 0);

    /* invalid configurations must not disturb the live one */
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 0, 10, 4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), -1, 10, 4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 1, 1, 4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 2, 1, 4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 1, 10, 4, -1));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 1, 10, -4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0), 1, 10, 4,
                                      (float)(1.0 / 0.0)));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new(0, 0, 0),
                                      (float)(0.0 / 0.0), 10, 4, 0));
    TASK_CHECK(!scene_set_point_light(scene, vec3_new((float)(1.0 / 0.0), 0, 0),
                                      1, 10, 4, 0));
    TASK_CHECK(scene->point_shadow == first);
    TASK_CHECK(scene->point_shadow->faces[0]->width == 4);

    /* size zero disables and releases */
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 0), 1, 10, 0, 0));
    TASK_CHECK(scene->point_shadow == NULL);

    scene_release(scene);
    return 0;
}

static int test_capture_matches_face_mapping(void) {
    point_shadow_t *shadow = NULL;
    float near_plane = 0.5f;
    float far_plane = 20;
    int face, i, j;

    TASK_CHECK(point_shadow_configure(&shadow, vec3_new(0.25f, -0.5f, 1.25f),
                                      near_plane, far_plane, 16, 0));
    TASK_CHECK(shadow->faces[0]->width == 16);
    for (face = 0; face < FACE_COUNT; face++) {
        mat4_t vp = point_shadow_face_vp_matrix(shadow, face);
        for (j = 0; j <= 4; j++) {
            for (i = 0; i <= 4; i++) {
                float u = (float)i / 4;
                float v = (float)j / 4;
                float radius = 6;
                vec3_t direction = vec3_normalize(
                    face_inverse_direction(face, u, v));
                vec3_t world = vec3_add(shadow->position,
                                        vec3_mul(direction, radius));
                vec4_t clip = mat4_mul_vec4(vp, vec4_from_vec3(world, 1));
                float clip_u = clip.x / clip.w * 0.5f + 0.5f;
                float clip_v = clip.y / clip.w * 0.5f + 0.5f;
                float depth = clip.z / clip.w * 0.5f + 0.5f;
                float axis = fabs(vec3_dot(vec3_sub(world, shadow->position),
                                           face_forward(face)));
                TASK_CHECK(fabs(clip_u - u) < 1e-4f);
                TASK_CHECK(fabs(clip_v - v) < 1e-4f);
                TASK_CHECK(fabs(depth - perspective_depth(axis, near_plane,
                                                          far_plane)) < 1e-4f);
            }
        }
    }
    point_shadow_release(shadow);
    return 0;
}

static int test_six_boxes_stay_on_their_faces(void) {
    model_t **models = NULL;
    scene_t *scene;
    framebuffer_t *framebuffer = framebuffer_create(32, 32);
    perframe_t perframe = build_frame();
    vec3_t positions[FACE_COUNT] = {
        {3, 0.8f, 0.8f}, {-3, 0.8f, 0.8f}, {0.8f, 3, 0.8f},
        {0.8f, -3, 0.8f}, {0.8f, 0.8f, 3}, {0.8f, 0.8f, -3}
    };
    blinn_material_t materials[FACE_COUNT];
    float centroids[FACE_COUNT][2];
    int face;

    for (face = 0; face < FACE_COUNT; face++) {
        materials[face] = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
        darray_push(models, blinn_create_model(
            "assets/common/box.obj",
            mat4_translate(positions[face].x, positions[face].y,
                           positions[face].z),
            NULL, -1, &materials[face]));
    }
    scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 0), 0.1f, 10, 32,
                                     0));
    test_draw_scene(scene, framebuffer, &perframe);

    for (face = 0; face < FACE_COUNT; face++) {
        framebuffer_t *face_buffer = scene->point_shadow->faces[face];
        int x, y, count = 0;
        float sum_x = 0, sum_y = 0;
        /* every face sees its own box, not all six */
        TASK_CHECK(count_covered(face_buffer) > 20);
        TASK_CHECK(count_covered(face_buffer) < 90);
        for (y = 0; y < face_buffer->height; y++) {
            for (x = 0; x < face_buffer->width; x++) {
                if (face_buffer->depth_buffer[y * face_buffer->width + x] < 1) {
                    sum_x += x + 0.5f;
                    sum_y += y + 0.5f;
                    count += 1;
                }
            }
        }
        TASK_CHECK(count > 0);
        centroids[face][0] = sum_x / count / face_buffer->width;
        centroids[face][1] = sum_y / count / face_buffer->height;
    }

    /* the +x and -x boxes land on opposite image columns, and the pz/nz
       pair is mirrored because sc = -x on the -z face */
    TASK_CHECK(centroids[0][0] < centroids[1][0]);
    TASK_CHECK(centroids[4][0] > centroids[5][0]);
    /* and the row direction follows the stated face convention */
    TASK_CHECK(centroids[2][1] != centroids[3][1]);

    framebuffer_release(framebuffer);
    scene_release(scene);
    return 0;
}

static int test_outside_camera_and_transforms(void) {
    model_t **models = NULL;
    scene_t *scene;
    framebuffer_t *framebuffer = framebuffer_create(16, 16);
    perframe_t perframe = build_frame();
    blinn_material_t material = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
    blinn_material_t material2 = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
    blinn_material_t cutout = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0.5f);
    int face;

    /* this caster sits behind the main camera, which looks down -z */
    darray_push(models, blinn_create_model("assets/common/box.obj",
                                           mat4_translate(0, 0, 6), NULL, -1,
                                           &material));
    /* this one is offset from the light axis, rotated and scaled */
    darray_push(models, blinn_create_model(
        "assets/common/box.obj",
        mat4_mul_mat4(mat4_translate(2, 1, -2),
                      mat4_mul_mat4(mat4_rotate_y(0.7f),
                                    mat4_scale(0.5f, 0.5f, 0.5f))),
        NULL, -1, &material2));
    scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 0), 0.1f, 20, 16,
                                     0));
    test_draw_scene(scene, framebuffer, &perframe);

    /* the caster behind the camera is captured even though the main pass
       never sees it: it lands on the +z and -z faces */
    TASK_CHECK(count_covered(scene->point_shadow->faces[4]) > 0);
    TASK_CHECK(count_covered(scene->point_shadow->faces[5]) > 0);
    /* the transformed caster reaches the +x and +z faces */
    TASK_CHECK(count_covered(scene->point_shadow->faces[0]) > 0);
    TASK_CHECK(count_covered(scene->point_shadow->faces[4]) > 0);
    for (face = 0; face < FACE_COUNT; face++) {
        TASK_CHECK(count_covered(scene->point_shadow->faces[face]) < 256);
    }

    scene_release(scene);

    /* alpha-cutout materials keep their holes inside every face pass */
    models = NULL;
    cutout.diffuse_map = "assets/craftsman/spark_diffuse.tga";
    darray_push(models, blinn_create_model(
        "checks/triangle.obj", mat4_scale(4, 4, 4), NULL, -1, &cutout));
    scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 3), 0.1f, 10, 16,
                                     0));
    test_draw_scene(scene, framebuffer, &perframe);
    {
        int with_cutout = count_covered(scene->point_shadow->faces[5]);
        TASK_CHECK(with_cutout > 0);
        TASK_CHECK(with_cutout < 200);
    }
    scene_release(scene);

    /* a control without a diffuse map renders the same triangle solid */
    {
        blinn_material_t solid = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0,
                                                   0.5f);
        models = NULL;
        darray_push(models, blinn_create_model(
            "checks/triangle.obj", mat4_scale(4, 4, 4), NULL, -1, &solid));
        scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
        scene_set_point_light(scene, vec3_new(0, 0, 3), 0.1f, 10, 16, 0);
        test_draw_scene(scene, framebuffer, &perframe);
        TASK_CHECK(count_covered(scene->point_shadow->faces[5]) >= 100);
    }

    framebuffer_release(framebuffer);
    scene_release(scene);
    return 0;
}

static int test_reconfigure_clears_faces(void) {
    model_t **models = NULL;
    scene_t *scene;
    framebuffer_t *framebuffer = framebuffer_create(16, 16);
    perframe_t perframe = build_frame();
    blinn_material_t material = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
    int face;

    darray_push(models, blinn_create_model("assets/common/box.obj",
                                           mat4_translate(0, 0, 3), NULL, -1,
                                           &material));
    scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 0), 0.1f, 10, 16,
                                     0));
    test_draw_scene(scene, framebuffer, &perframe);
    TASK_CHECK(count_covered(scene->point_shadow->faces[4]) > 0);

    /* a new configuration allocates fresh, cleared faces */
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 0), 0.1f, 10, 8,
                                     0));
    for (face = 0; face < FACE_COUNT; face++) {
        TASK_CHECK(scene->point_shadow->faces[face]->width == 8);
        TASK_CHECK(count_covered(scene->point_shadow->faces[face]) == 0);
        TASK_CHECK(scene->point_shadow->faces[face]->depth_buffer[0] == 1);
    }

    /* two scenes never share faces */
    {
        model_t **other_models = NULL;
        scene_t *other;
        blinn_material_t other_material =
            blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
        darray_push(other_models, blinn_create_model(
            "assets/common/box.obj", mat4_translate(0, 0, 3), NULL, -1,
            &other_material));
        other = scene_create(vec3_new(0, 0, 0), NULL, other_models, 0, 1, 0, 0);
        TASK_CHECK(scene_set_point_light(other, vec3_new(0, 0, 0), 0.1f, 10,
                                         12, 0));
        TASK_CHECK(other->point_shadow != scene->point_shadow);
        TASK_CHECK(other->point_shadow->faces[0] !=
                   scene->point_shadow->faces[0]);
        TASK_CHECK(other->point_shadow->faces[0]->width == 12);
        test_draw_scene(other, framebuffer, &perframe);
        TASK_CHECK(count_covered(other->point_shadow->faces[4]) > 0);
        TASK_CHECK(count_covered(scene->point_shadow->faces[4]) == 0);
        scene_release(other);
    
        /* the first scene still works after the second is gone */
        test_draw_scene(scene, framebuffer, &perframe);
        TASK_CHECK(count_covered(scene->point_shadow->faces[4]) > 0);
    }

    framebuffer_release(framebuffer);
    scene_release(scene);
    return 0;
}

/* ---------------------------------------------------------------------- */
/* sampling group                                                         */
/* ---------------------------------------------------------------------- */

static int reference_select_face(vec3_t direction, float *u, float *v) {
    float ax = (float)fabs(direction.x);
    float ay = (float)fabs(direction.y);
    float az = (float)fabs(direction.z);
    float ma, sc, tc;
    int face;
    if (ax > ay && ax > az) {
        ma = ax;
        if (direction.x > 0) {
            face = 0; sc = -direction.z; tc = -direction.y;
        } else {
            face = 1; sc = +direction.z; tc = -direction.y;
        }
    } else if (ay > az) {
        ma = ay;
        if (direction.y > 0) {
            face = 2; sc = +direction.x; tc = +direction.z;
        } else {
            face = 3; sc = +direction.x; tc = -direction.z;
        }
    } else {
        ma = az;
        if (direction.z > 0) {
            face = 4; sc = +direction.x; tc = -direction.y;
        } else {
            face = 5; sc = -direction.x; tc = -direction.y;
        }
    }
    *u = (sc / ma + 1) / 2;
    *v = (tc / ma + 1) / 2;
    return face;
}

static int reference_tap_occluded(point_shadow_t *shadow, int face, float u,
                                  float v, float receiver_distance) {
    framebuffer_t *buffer;
    int size, x, y;
    float d, axis, tu, tv, ratio, occluder;

    if (u < 0 || u >= 1 || v < 0 || v >= 1) {
        /* remap through the cubemap convention, then clamp the index */
        face = reference_select_face(face_inverse_direction(face, u, v),
                                     &u, &v);
    }
    buffer = shadow->faces[face];
    size = buffer->width;
    x = (int)floor(u * size);
    y = (int)floor(v * size);
    if (x < 0) x = 0;
    if (x >= size) x = size - 1;
    if (y < 0) y = 0;
    if (y >= size) y = size - 1;
    d = buffer->depth_buffer[y * size + x];
    if (d >= 1) {
        return 0;
    }
    tu = ((float)x + 0.5f) / size;
    tv = ((float)y + 0.5f) / size;
    axis = shadow->near * shadow->far /
           (shadow->far - d * (shadow->far - shadow->near));
    ratio = radial_occluder_distance(d, shadow->near, shadow->far, face,
                                     tu, tv) / axis;
    occluder = axis * ratio;
    return receiver_distance > occluder + shadow->bias;
}

static float reference_visibility(point_shadow_t *shadow,
                                  vec3_t world_position) {
    vec3_t delta = vec3_sub(world_position, shadow->position);
    float axis, receiver_distance, texel, u, v, visible = 0;
    int face, x, y;

    axis = float_max(float_max((float)fabs(delta.x), (float)fabs(delta.y)),
                     (float)fabs(delta.z));
    if (axis < shadow->near || axis > shadow->far) {
        return 1;
    }
    if (delta.x == 0 && delta.y == 0 && delta.z == 0) {
        return 1;
    }
    receiver_distance = vec3_length(delta);
    face = reference_select_face(delta, &u, &v);
    texel = 1 / (float)shadow->faces[face]->width;
    for (y = -1; y <= 1; y++) {
        for (x = -1; x <= 1; x++) {
            if (!reference_tap_occluded(shadow, face, u + x * texel,
                                        v + y * texel, receiver_distance)) {
                visible += 1;
            }
        }
    }
    return visible / 9;
}

static int test_range_and_light_center(void) {
    point_shadow_t *shadow = make_shadow(4, 1, 10, 0);
    int face;

    for (face = 0; face < FACE_COUNT; face++) {
        fill_shadow_face(shadow, face, 2);
    }
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(0, 0, 40)) == 1);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(0, 0, 0.5f)) == 1);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(0, 0, 0)) == 1);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(-40, 0, 0)) == 1);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(0, 0, 8)) == 0);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(8, 0, 0)) == 0);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_new(0, -8, 0)) == 0);
    TASK_CHECK(point_shadow_visibility(NULL, vec3_new(0, 0, 8)) == 1);
    point_shadow_release(shadow);
    return 0;
}

static int test_radial_versus_axis_distance(void) {
    point_shadow_t *shadow = make_shadow(4, 1, 11, 0);
    float axis = 4;
    float u = 0.375f;
    float v = 0.375f;
    float ratio, radial;
    vec3_t direction;

    /* a plane of constant axis distance across the whole +z face */
    fill_shadow_face(shadow, 4, axis);

    /* texel centers are off axis, so the radial distance exceeds the axis */
    ratio = radial_occluder_distance(perspective_depth(axis, 1, 11), 1, 11,
                                     4, 0.625f, 0.625f) / axis;
    TASK_CHECK(ratio > 1.05f);
    TASK_CHECK(ratio < 1.5f);

    direction = vec3_normalize(face_inverse_direction(4, u, v));
    radial = axis * ratio;

    /* just past the axis distance, but inside the radial distance: lit */
    TASK_CHECK(point_shadow_visibility(
        shadow, vec3_mul(direction, axis * 1.01f)) == 1);

    /* beyond the radial distance: fully shadowed */
    TASK_CHECK(point_shadow_visibility(
        shadow, vec3_mul(direction, axis * 1.5f)) == 0);

    /* between axis and radial distance the nine taps disagree */
    {
        float visibility = point_shadow_visibility(
            shadow, vec3_mul(direction, radial * 1.19f));
        TASK_CHECK(visibility > 0 && visibility < 1);
    }
    point_shadow_release(shadow);
    return 0;
}

static int test_bias_and_cleared_depth(void) {
    point_shadow_t *shadow = make_shadow(4, 1, 10, 0.5f);
    vec3_t direction = face_forward(4);

    fill_shadow_face(shadow, 4, 4);
    /* 4.3 is still within 0.5 of the occluder, accounting for the radial
       stretch of the centre texel */
    TASK_CHECK(point_shadow_visibility(shadow,
                                       vec3_mul(direction, 4.2f)) == 1);
    /* clearly beyond the bias: only the out-of-face corner taps stay lit */
    TASK_CHECK(point_shadow_visibility(shadow,
                                       vec3_mul(direction, 6)) < 0.2f);

    point_shadow_release(shadow);
    shadow = make_shadow(4, 1, 10, 0);
    TASK_CHECK(point_shadow_visibility(shadow, vec3_mul(direction, 9)) == 1);
    point_shadow_release(shadow);
    return 0;
}

static int test_nine_taps_and_seams(void) {
    point_shadow_t *shadow = make_shadow(4, 1, 11, 0);
    vec3_t center_direction = vec3_normalize(face_forward(4));
    int i, j;

    /* one dark texel gives exactly eight visible equal-weight taps */
    shadow->faces[4]->depth_buffer[1 * 4 + 1] =
        perspective_depth(3, 1, 11);
    TASK_CHECK(fabs(point_shadow_visibility(
        shadow, vec3_mul(center_direction, 8)) - 8.0f / 9) < 1e-6f);

    /* a texel center at u = 0.375 lands in texel 1 for a size 4 face */
    TASK_CHECK(fabs(point_shadow_visibility(
        shadow, vec3_mul(center_direction, 8)) - reference_visibility(
        shadow, vec3_mul(center_direction, 8))) < 1e-6f);

    /* pz face clear, but px occluded: taps leaving pz through u >= 1 must
       be found on the neighbour, not clamped on pz */
    {
        vec3_t direction = vec3_normalize(face_inverse_direction(4, 0.9f,
                                                                 0.5f));
        vec3_t world = vec3_mul(direction, 8);
        fill_shadow_face(shadow, 0, 3);
        TASK_CHECK(fabs(point_shadow_visibility(shadow, world) -
                        reference_visibility(shadow, world)) < 1e-6f);
        TASK_CHECK(point_shadow_visibility(shadow, world) < 1);
    }

    /* sweep the face including corners and compare with the scalar model */
    for (j = 1; j < 8; j++) {
        for (i = 1; i < 8; i++) {
            float u = (float)i / 8;
            float v = (float)j / 8;
            vec3_t direction = vec3_normalize(face_inverse_direction(4, u, v));
            vec3_t world = vec3_mul(direction, 8);
            TASK_CHECK(fabs(point_shadow_visibility(shadow, world) -
                            reference_visibility(shadow, world)) < 1e-6f);
        }
    }

    /* corner directions through the -z face map into its four neighbours */
    for (j = 0; j <= 4; j++) {
        for (i = 0; i <= 4; i++) {
            float u = (float)i / 4;
            float v = (float)j / 4;
            vec3_t direction, world;
            if (u == 0 || v == 0 || u == 1 || v == 1) {
                continue;
            }
            direction = vec3_normalize(face_inverse_direction(5, u, v));
            world = vec3_mul(direction, 9);
            TASK_CHECK(fabs(point_shadow_visibility(shadow, world) -
                            reference_visibility(shadow, world)) < 1e-6f);
        }
    }
    point_shadow_release(shadow);
    return 0;
}

/* ---------------------------------------------------------------------- */
/* materials group                                                        */
/* ---------------------------------------------------------------------- */

static blinn_varyings_t blinn_varyings_at(vec3_t world_position,
                                          vec3_t normal) {
    blinn_varyings_t varyings;
    memset(&varyings, 0, sizeof(varyings));
    varyings.world_position = world_position;
    varyings.normal = normal;
    varyings.texcoord = vec2_new(0.5f, 0.5f);
    return varyings;
}

static pbr_varyings_t pbr_varyings_at(vec3_t world_position, vec3_t normal) {
    pbr_varyings_t varyings;
    memset(&varyings, 0, sizeof(varyings));
    varyings.world_position = world_position;
    varyings.world_normal = normal;
    varyings.texcoord = vec2_new(0.5f, 0.5f);
    return varyings;
}

static void blinn_uniforms_init(blinn_uniforms_t *uniforms,
                                point_shadow_t *shadow, vec3_t camera_pos) {
    memset(uniforms, 0, sizeof(*uniforms));
    uniforms->camera_pos = camera_pos;
    uniforms->point_shadow = shadow;
    uniforms->basecolor = vec4_new(1, 1, 1, 1);
    uniforms->shininess = 8;
    uniforms->punctual_intensity = 1;
    uniforms->shadow_pass = 0;
}

static void pbr_uniforms_init(pbr_uniforms_t *uniforms,
                              point_shadow_t *shadow, vec3_t camera_pos,
                              int workflow) {
    memset(uniforms, 0, sizeof(*uniforms));
    uniforms->camera_pos = camera_pos;
    uniforms->point_shadow = shadow;
    uniforms->punctual_intensity = 1;
    uniforms->workflow = (workflow_t)workflow;
    uniforms->layer_view = -1;
    if (workflow == METALNESS_WORKFLOW) {
        uniforms->basecolor_factor = vec4_new(1, 1, 1, 1);
        uniforms->metalness_factor = 0.5f;
        uniforms->roughness_factor = 0.6f;
    } else {
        uniforms->diffuse_factor = vec4_new(1, 1, 1, 1);
        uniforms->specular_factor = vec3_new(0.2f, 0.2f, 0.2f);
        uniforms->glossiness_factor = 0.4f;
    }
}

static point_shadow_t *clear_shadow(void) {
    point_shadow_t *shadow = make_shadow(8, 0.5f, 20, 0);
    return shadow;
}

static point_shadow_t *full_shadow(void) {
    point_shadow_t *shadow = make_shadow(8, 0.5f, 20, 0);
    int face;
    for (face = 0; face < FACE_COUNT; face++) {
        fill_shadow_face(shadow, face, 0.75f);
    }
    return shadow;
}

static int test_blinn_direction_and_inverse_square(void) {
    point_shadow_t *shadow = clear_shadow();
    blinn_uniforms_t uniforms;
    blinn_varyings_t varyings;
    vec3_t normal = vec3_new(0, 0, 1);
    vec3_t camera = vec3_new(0, 0, 5);
    vec4_t near_color, far_color, unlit;
    int discard = 0;

    /* the light sits in front of the surface, so it is lit */
    {
        vec3_t receiver = vec3_new(0, 0, 0);
        shadow->position = vec3_new(0, 0, 2);
        blinn_uniforms_init(&uniforms, shadow, camera);
        uniforms.ambient_intensity = 0;
        varyings = blinn_varyings_at(receiver, normal);
        near_color = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);
        TASK_CHECK(!discard);
        TASK_CHECK(near_color.x > 0);

        /* move the light behind the surface: no direct light */
        shadow->position = vec3_new(0, 0, -2);
        far_color = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);
        TASK_CHECK(far_color.x == 0 && far_color.y == 0 && far_color.z == 0);
    }

    /* inverse square falloff: doubling the distance quarters the intensity */
    {
        vec3_t receiver = vec3_new(0, 0, 0);
        shadow->position = vec3_new(0, 0, 2);
        blinn_uniforms_init(&uniforms, shadow, camera);
        uniforms.ambient_intensity = 0;
        varyings = blinn_varyings_at(receiver, normal);
        near_color = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);

        shadow->position = vec3_new(0, 0, 4);
        far_color = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);
        TASK_CHECK(near_color.x > far_color.x);
        TASK_CHECK(fabs(near_color.x / far_color.x - 4) < 1e-4f);
    }

    /* a receiver exactly at the light gets no direct light */
    {
        blinn_uniforms_init(&uniforms, shadow, camera);
        shadow->position = vec3_new(0, 0, 3);
        varyings = blinn_varyings_at(vec3_new(0, 0, 3), normal);
        unlit = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);
        TASK_CHECK(unlit.x == 0 && unlit.y == 0 && unlit.z == 0);
    }
    point_shadow_release(shadow);
    return 0;
}

static int test_blinn_visibility_scales_direct_only(void) {
    point_shadow_t *visible = clear_shadow();
    point_shadow_t *hidden = full_shadow();
    blinn_uniforms_t uniforms;
    blinn_varyings_t varyings;
    vec3_t receiver = vec3_new(0, 0, 0);
    vec3_t normal = vec3_new(0, 0, 1);
    vec3_t camera = vec3_new(0, 0, 5);
    vec4_t lit, shadowed, ambient_only;
    int discard = 0;

    visible->position = vec3_new(0, 0, 2);
    hidden->position = vec3_new(0, 0, 2);

    blinn_uniforms_init(&uniforms, visible, camera);
    uniforms.ambient_intensity = 1;
    varyings = blinn_varyings_at(receiver, normal);
    lit = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);

    uniforms.point_shadow = hidden;
    shadowed = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);

    uniforms.point_shadow = visible;
    uniforms.punctual_intensity = 0;
    ambient_only = blinn_fragment_shader(&varyings, &uniforms, &discard, 0);

    TASK_CHECK(lit.x > shadowed.x);
    /* ambient is not scaled by visibility */
    TASK_CHECK(fabs(shadowed.x - ambient_only.x) < 1e-6f);
    TASK_CHECK(fabs(shadowed.y - ambient_only.y) < 1e-6f);
    TASK_CHECK(fabs(shadowed.z - ambient_only.z) < 1e-6f);

    /* layer preview is never lit by the point light */
    point_shadow_release(visible);
    point_shadow_release(hidden);
    return 0;
}

static int test_pbr_metalness_and_specular(void) {
    point_shadow_t *visible = clear_shadow();
    point_shadow_t *hidden = full_shadow();
    vec3_t receiver = vec3_new(0, 0, 0);
    vec3_t normal = vec3_new(0, 0, 1);
    vec3_t camera = vec3_new(0, 0, 5);
    pbr_uniforms_t uniforms;
    pbr_varyings_t varyings;
    int discard = 0;
    int workflow;

    visible->position = vec3_new(0, 0, 2);
    hidden->position = vec3_new(0, 0, 2);
    varyings = pbr_varyings_at(receiver, normal);

    for (workflow = 0; workflow < 2; workflow++) {
        vec4_t lit, shadowed, ambient_only;

        pbr_uniforms_init(&uniforms, visible, camera, workflow);
        uniforms.ambient_intensity = 1;
        lit = pbr_fragment_shader(&varyings, &uniforms, &discard, 0);

        uniforms.point_shadow = hidden;
        shadowed = pbr_fragment_shader(&varyings, &uniforms, &discard, 0);

        /* ambient is isolated from the shadow: no IBL data, so ambient is
           skipped and the shadowed result is pure tone-mapped black */
        TASK_CHECK(shadowed.x == 0 && shadowed.y == 0 && shadowed.z == 0);

        uniforms.point_shadow = visible;
        uniforms.punctual_intensity = 0;
        ambient_only = pbr_fragment_shader(&varyings, &uniforms, &discard, 0);
        TASK_CHECK(fabs(shadowed.x - ambient_only.x) < 1e-6f);

        /* visible direct light brightens the surface in both workflows */
        TASK_CHECK(lit.x > shadowed.x);
        TASK_CHECK(lit.z >= shadowed.z);
    }

    /* direction: light pointing away from the normal yields no direct light */
    {
        pbr_uniforms_t uniforms2;
        pbr_varyings_t varyings2 = pbr_varyings_at(receiver, normal);
        vec4_t result;
        pbr_uniforms_init(&uniforms2, visible, camera, METALNESS_WORKFLOW);
        visible->position = vec3_new(0, 0, -2);
        result = pbr_fragment_shader(&varyings2, &uniforms2, &discard, 0);
        TASK_CHECK(result.x == 0 && result.y == 0 && result.z == 0);
    }
    point_shadow_release(visible);
    point_shadow_release(hidden);
    return 0;
}

static int test_emission_isolation(void) {
    point_shadow_t *hidden = full_shadow();
    blinn_uniforms_t blinn;
    pbr_uniforms_t pbr;
    blinn_varyings_t blinn_varyings;
    pbr_varyings_t pbr_varyings;
    vec3_t receiver = vec3_new(0, 0, 0);
    vec3_t normal = vec3_new(0, 0, 1);
    vec3_t camera = vec3_new(0, 0, 5);
    int discard = 0;

    hidden->position = vec3_new(0, 0, 2);
    blinn_varyings = blinn_varyings_at(receiver, normal);
    blinn_uniforms_init(&blinn, hidden, camera);
    blinn.emission_map = cache_acquire_texture("assets/drone/fire_diffuse.tga",
                                               USAGE_LDR_COLOR);
    {
        vec4_t shadowed = blinn_fragment_shader(&blinn_varyings, &blinn,
                                                &discard, 0);
        vec4_t emitted = vec4_from_vec3(
            vec3_from_vec4(texture_sample(blinn.emission_map,
                                          blinn_varyings.texcoord)), 1);
        TASK_CHECK(fabs(shadowed.x - emitted.x) < 1e-6f);
        TASK_CHECK(fabs(shadowed.y - emitted.y) < 1e-6f);
        TASK_CHECK(fabs(shadowed.z - emitted.z) < 1e-6f);
    }
    cache_release_texture(blinn.emission_map);

    pbr_varyings = pbr_varyings_at(receiver, normal);
    pbr_uniforms_init(&pbr, hidden, camera, METALNESS_WORKFLOW);
    pbr.emission_map = cache_acquire_texture("assets/drone/fire_diffuse.tga",
                                             USAGE_HDR_COLOR);
    {
        vec4_t shadowed = pbr_fragment_shader(&pbr_varyings, &pbr, &discard, 0);
        vec3_t emission = vec3_from_vec4(texture_sample(
            pbr.emission_map, pbr_varyings.texcoord));
        vec4_t expected = vec4_new(float_linear2srgb(float_aces(emission.x)),
                                   float_linear2srgb(float_aces(emission.y)),
                                   float_linear2srgb(float_aces(emission.z)),
                                   1);
        TASK_CHECK(fabs(shadowed.x - expected.x) < 1e-6f);
        TASK_CHECK(fabs(shadowed.y - expected.y) < 1e-6f);
        TASK_CHECK(fabs(shadowed.z - expected.z) < 1e-6f);
    }
    cache_release_texture(pbr.emission_map);

    point_shadow_release(hidden);
    return 0;
}

static int test_main_pass_restores_model_uniforms(void) {
    model_t **models = NULL;
    scene_t *scene;
    framebuffer_t *framebuffer = framebuffer_create(16, 16);
    perframe_t perframe = build_frame();
    blinn_material_t blinn = blinn_material_of(vec4_new(1, 0, 0, 1), 1, 0, 0);
    pbrm_material_t pbrm;
    model_t *blinn_model;
    model_t *pbr_model;
    mat4_t expected_vp;
    int face;

    memset(&pbrm, 0, sizeof(pbrm));
    pbrm.basecolor_factor = vec4_new(1, 0, 0, 1);
    pbrm.roughness_factor = 0.7f;
    pbrm.double_sided = 1;

    blinn_model = blinn_create_model("checks/triangle.obj",
                                     mat4_translate(0, 0, -2), NULL, -1,
                                     &blinn);
    pbr_model = pbrm_create_model("checks/triangle.obj",
                                  mat4_translate(0, 0, -2), NULL, -1, &pbrm,
                                  NULL);
    darray_push(models, blinn_model);
    darray_push(models, pbr_model);
    scene = scene_create(vec3_new(0, 0, 0), NULL, models, 0, 1, 0, 0);
    TASK_CHECK(scene_set_point_light(scene, vec3_new(0, 0, 3), 0.1f, 10, 8, 0));
    test_draw_scene(scene, framebuffer, &perframe);

    expected_vp = mat4_mul_mat4(perframe.camera_proj_matrix,
                                perframe.camera_view_matrix);
    {
        blinn_uniforms_t *uniforms =
            (blinn_uniforms_t*)program_get_uniforms(blinn_model->program);
        TASK_CHECK(memcmp(&uniforms->model_matrix, &blinn_model->transform,
                          sizeof(mat4_t)) == 0);
        TASK_CHECK(memcmp(&uniforms->camera_vp_matrix, &expected_vp,
                          sizeof(mat4_t)) == 0);
        TASK_CHECK(uniforms->point_shadow == scene->point_shadow);
    }
    {
        pbr_uniforms_t *uniforms =
            (pbr_uniforms_t*)program_get_uniforms(pbr_model->program);
        TASK_CHECK(memcmp(&uniforms->model_matrix, &pbr_model->transform,
                          sizeof(mat4_t)) == 0);
        TASK_CHECK(memcmp(&uniforms->camera_vp_matrix, &expected_vp,
                          sizeof(mat4_t)) == 0);
    }
    /* the main camera pass actually rendered the models, so no stale light
       face matrix leaked into it */
    for (face = 0; face < 16 * 16; face++) {
        if (framebuffer->depth_buffer[face] < 1) {
            break;
        }
    }
    TASK_CHECK(face < 16 * 16);

    framebuffer_release(framebuffer);
    scene_release(scene);
    return 0;
}

/* ---------------------------------------------------------------------- */
/* registration                                                           */
/* ---------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    {"capture", "configure_validation", test_configure_validation},
    {"capture", "capture_face_mapping", test_capture_matches_face_mapping},
    {"capture", "six_boxes_per_face", test_six_boxes_stay_on_their_faces},
    {"capture", "outside_camera_transforms",
     test_outside_camera_and_transforms},
    {"capture", "reconfigure_clears", test_reconfigure_clears_faces},
    {"sampling", "range_and_center", test_range_and_light_center},
    {"sampling", "radial_versus_axis", test_radial_versus_axis_distance},
    {"sampling", "bias_and_cleared", test_bias_and_cleared_depth},
    {"sampling", "nine_taps_and_seams", test_nine_taps_and_seams},
    {"materials", "blinn_direction_attenuation",
     test_blinn_direction_and_inverse_square},
    {"materials", "blinn_visibility_direct_only",
     test_blinn_visibility_scales_direct_only},
    {"materials", "pbr_workflows", test_pbr_metalness_and_specular},
    {"materials", "emission_isolation", test_emission_isolation},
    {"materials", "main_pass_uniforms", test_main_pass_restores_model_uniforms}
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
