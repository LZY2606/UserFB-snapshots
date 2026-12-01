/*
 * wave_material.c - Pingo wave-material example.
 *
 * Usage: wave_material <output.ppm>
 *
 * Renders one scene into the in-memory backend and writes a P6 PPM:
 *   - a near, screen-parallel panel with a high-frequency ripple field whose
 *     per-pixel footprint is tiny, so the analytic convolution leaves the
 *     fine stripes and the filtered bump crisp;
 *   - a far, strongly slanted panel sharing the same read-only WaveField,
 *     where the perspective footprint is large and anisotropic, so the same
 *     continuous field is filtered into smooth color gradients and a soft
 *     normal perturbation instead of point-sampled jitter.
 *
 * The example also verifies that real non-background pixels were drawn and
 * prints a high-frequency energy comparison between the two panels.
 *
 * Build/run through task_support/run.sh target (it compiles this file with
 * the production closure and the memory backend).
 */

#include "render/entity.h"
#include "render/material.h"
#include "render/mesh.h"
#include "render/object.h"
#include "render/renderer.h"
#include "render/state.h"
#include "render/texture.h"
#include "render/wave_field.h"
#include "render/wave_material.h"
#include "render/tests/memory_backend.h"

#include "math/fun.h"
#include "math/mat4.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_W 480
#define DEMO_H 360

/* Two-triangle quad in the local XY plane, centered on the origin. */
static void make_quad(Mesh *mesh, uint16_t *idx, Vec3f *pos, Vec2f *uv,
                      double hx, double hy) {
  pos[0] = (Vec3f){(float)-hx, (float)-hy, 0.0f};
  pos[1] = (Vec3f){(float)hx, (float)-hy, 0.0f};
  pos[2] = (Vec3f){(float)hx, (float)hy, 0.0f};
  pos[3] = (Vec3f){(float)-hx, (float)hy, 0.0f};
  uv[0] = (Vec2f){0.0f, 0.0f};
  uv[1] = (Vec2f){1.0f, 0.0f};
  uv[2] = (Vec2f){1.0f, 1.0f};
  uv[3] = (Vec2f){0.0f, 1.0f};
  idx[0] = 0;
  idx[1] = 1;
  idx[2] = 2;
  idx[3] = 0;
  idx[4] = 2;
  idx[5] = 3;
  mesh->indexes_count = 6;
  mesh->pos_indices = idx;
  mesh->tex_indices = idx;
  mesh->positions = pos;
  mesh->textCoord = uv;
}

/* Projects a local point with the same pipeline object_render uses and
 * returns integer screen coordinates (used only for the demo's stats). */
static void project_point(const Vec3f *p, Mat4 model, Mat4 proj, int *sx,
                          int *sy) {
  Vec4f v = {p->x, p->y, p->z, 1.0f};
  Mat4 view_id = mat4Translate((Vec3f){0, 0, 0});
  Mat4 view_inv = mat4Inverse(&view_id);
  Mat4 vm = mat4MultiplyM(&view_inv, &model);
  Vec4f t = mat4MultiplyVec4(&v, &vm);
  Vec4f clip = mat4MultiplyVec4(&t, &proj);
  float nx = clip.x / clip.w;
  float ny = clip.y / clip.w;
  *sx = (int)(nx * (DEMO_W * 0.5f) + DEMO_W * 0.5f);
  *sy = (int)(ny * (DEMO_H * 0.5f) + DEMO_H * 0.5f);
}

static int write_ppm(const char *path, const Pixel *frame) {
  FILE *f = fopen(path, "wb");
  int y, x;
  unsigned char row[DEMO_W * 3];
  if (f == NULL) {
    fprintf(stderr, "demo: cannot open %s for writing\n", path);
    return 1;
  }
  if (fprintf(f, "P6\n%d %d\n255\n", DEMO_W, DEMO_H) < 0) {
    fclose(f);
    return 1;
  }
  /* Frame row 0 is the bottom of the image, so emit rows in reverse. */
  for (y = 0; y < DEMO_H; ++y) {
    const Pixel *src = &frame[(DEMO_H - 1 - y) * DEMO_W];
    for (x = 0; x < DEMO_W; ++x) {
      row[x * 3 + 0] = src[x].r;
      row[x * 3 + 1] = src[x].g;
      row[x * 3 + 2] = src[x].b;
    }
    if (fwrite(row, 1, sizeof row, f) != sizeof row) {
      fprintf(stderr, "demo: short write\n");
      fclose(f);
      return 1;
    }
  }
  if (fclose(f) != 0)
    return 1;
  return 0;
}

/* Mean absolute horizontal luminance difference inside a screen rect: a
 * simple high-frequency energy measure of the painted panel. */
static double hf_energy(const Pixel *frame, int x0, int y0, int x1, int y1) {
  double sum = 0.0;
  long count = 0;
  int y, x;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > DEMO_W) x1 = DEMO_W;
  if (y1 > DEMO_H) y1 = DEMO_H;
  for (y = y0; y < y1; ++y) {
    for (x = x0 + 1; x < x1; ++x) {
      const Pixel *a = &frame[y * DEMO_W + x - 1];
      const Pixel *b = &frame[y * DEMO_W + x];
      double la = 0.2126 * a->r + 0.7152 * a->g + 0.0722 * a->b;
      double lb = 0.2126 * b->r + 0.7152 * b->g + 0.0722 * b->b;
      sum += fabs(la - lb);
      ++count;
    }
  }
  return count ? sum / (double)count : 0.0;
}

static long count_nonbackground(const Pixel *frame) {
  long n = 0;
  int i;
  for (i = 0; i < DEMO_W * DEMO_H; ++i) {
    if ((int)frame[i].r + frame[i].g + frame[i].b > 24)
      ++n;
  }
  return n;
}

int main(int argc, char **argv) {
  const char *ppm_path = argc >= 2 ? argv[1] : "wave.ppm";
  MemoryBackend backend;
  Renderer renderer;
  Texture white_tex;
  Pixel white_texels[4] = {pixelFromRGBA(255, 255, 255, 255),
                           pixelFromRGBA(255, 255, 255, 255),
                           pixelFromRGBA(255, 255, 255, 255),
                           pixelFromRGBA(255, 255, 255, 255)};
  Material mat_near, mat_far;
  Mesh mesh_near, mesh_far;
  uint16_t idx_near[6], idx_far[6];
  Vec3f pos_near[4], pos_far[4];
  Vec2f uv_near[4], uv_far[4];
  Object obj_near, obj_far, dummy_obj;
  Entity ent_near, ent_far, root;
  Entity kids[2];
  Mesh empty_mesh;
  WaveAtom atoms[6];
  WaveField *field;
  WaveMaterial wm_near, wm_far;
  Mat4 proj, view_id, model_near, rot_far, trans_far, model_far;
  int near_cx, near_cy, far_x0 = DEMO_W, far_y0 = DEMO_H, far_x1 = 0,
      far_y1 = 0;
  long lit;
  double hf_near, hf_far;
  int k;

  if (memory_backend_init(&backend, (Vec2i){DEMO_W, DEMO_H}) != 0) {
    fprintf(stderr, "demo: backend init failed\n");
    return 1;
  }
  if (renderer_init(&renderer, (Vec2i){DEMO_W, DEMO_H},
                    (Backend *)&backend) != OK) {
    fprintf(stderr, "demo: renderer init failed\n");
    memory_backend_free(&backend);
    return 1;
  }
  /* The two panels are deliberately wound to survive the default culling;
   * disable culling anyway so framing cannot hide either panel. */
  renderer_enable_backface_culling(&renderer, false);
  renderer_enable_frustum_culling(&renderer, false);

  texture_init(&white_tex, (Vec2i){2, 2}, white_texels);
  material_init(&mat_near, &white_tex);
  material_init(&mat_far, &white_tex);

  /* One shared read-only field: a strong fine carrier plus broader and
   * lower-frequency atoms that keep the ripple continuous across the panel. */
  memset(atoms, 0, sizeof atoms);
  atoms[0].C[0][0] = atoms[0].C[1][1] = atoms[0].C[2][2] = 3.0;
  atoms[0].k[0] = 110.0;
  atoms[0].a = 1.0;
  atoms[0].phi = 0.0;

  atoms[1].C[0][0] = atoms[1].C[1][1] = atoms[1].C[2][2] = 2.0;
  atoms[1].mu[0] = 0.3;
  atoms[1].mu[1] = -0.2;
  atoms[1].k[1] = 70.0;
  atoms[1].a = 0.6;
  atoms[1].phi = 0.7;

  atoms[2].C[0][0] = atoms[2].C[1][1] = atoms[2].C[2][2] = 6.0;
  atoms[2].mu[0] = -0.5;
  atoms[2].mu[1] = 0.3;
  atoms[2].k[0] = 6.0;
  atoms[2].k[1] = 4.0;
  atoms[2].a = 0.5;
  atoms[2].phi = 1.3;

  atoms[3].C[0][0] = atoms[3].C[1][1] = atoms[3].C[2][2] = 0.8;
  atoms[3].mu[0] = 0.6;
  atoms[3].mu[1] = 0.5;
  atoms[3].k[0] = 60.0;
  atoms[3].k[1] = -50.0;
  atoms[3].a = 0.7;
  atoms[3].phi = 2.0;

  atoms[4].C[0][0] = atoms[4].C[1][1] = atoms[4].C[2][2] = 1.0;
  atoms[4].mu[0] = -0.7;
  atoms[4].mu[1] = -0.5;
  atoms[4].k[0] = -45.0;
  atoms[4].k[1] = 55.0;
  atoms[4].a = -0.6;
  atoms[4].phi = 0.2;

  atoms[5].C[0][0] = atoms[5].C[1][1] = atoms[5].C[2][2] = 4.0;
  atoms[5].k[0] = 14.0;
  atoms[5].k[2] = 9.0;
  atoms[5].a = 0.4;
  atoms[5].phi = -0.6;

  field = wave_field_create(atoms, 6);
  if (field == NULL) {
    fprintf(stderr, "demo: wave field creation failed\n");
    memory_backend_free(&backend);
    return 1;
  }

  wave_material_defaults(&wm_near);
  wm_near.field = field;
  wm_near.low[0] = 0.04;
  wm_near.low[1] = 0.10;
  wm_near.low[2] = 0.30;
  wm_near.high[0] = 1.0;
  wm_near.high[1] = 0.72;
  wm_near.high[2] = 0.20;
  wm_near.gain = 0.55;
  wm_near.bump = 0.0022;
  wm_near.tol_value = 1.0e-6;
  wm_near.tol_gradient = 1.0e-6;
  if (material_wave_bind(&mat_near, &wm_near) != OK) {
    fprintf(stderr, "demo: near wave bind rejected\n");
    return 1;
  }

  wave_material_defaults(&wm_far);
  wm_far.field = field; /* same read-only body, second material */
  wm_far.low[0] = 0.10;
  wm_far.low[1] = 0.05;
  wm_far.low[2] = 0.22;
  wm_far.high[0] = 0.35;
  wm_far.high[1] = 0.85;
  wm_far.high[2] = 0.95;
  wm_far.gain = 0.7;
  wm_far.bump = 0.0018;
  wm_far.tol_value = 1.0e-6;
  wm_far.tol_gradient = 1.0e-6;
  if (material_wave_bind(&mat_far, &wm_far) != OK) {
    fprintf(stderr, "demo: far wave bind rejected\n");
    return 1;
  }

  proj = mat4Perspective(1.0f, 50.0f, (float)DEMO_W / (float)DEMO_H, 0.6f);
  view_id = mat4Translate((Vec3f){0, 0, 0});
  renderer.camera_projection = proj;
  renderer.camera_view = view_id;

  /* Near panel: screen-parallel, close, shifted to the left. Its high
   * frequency carrier lands at roughly 7 px per ripple period, so the fine
   * stripes and their bump survive the small pixel footprint. */
  make_quad(&mesh_near, idx_near, pos_near, uv_near, 0.78, 0.78);
  object_init(&obj_near, &mesh_near, &mat_near);
  model_near = mat4Translate((Vec3f){-1.15f, 0.28f, -2.6f});
  entity_init(&ent_near, (Renderable *)&obj_near, model_near);

  /* Far panel: larger, rotated around Y into a receding slanted plane and
   * placed to the right and deeper. The rotation + perspective make the
   * object-local screen derivatives (hence Sigma) large and anisotropic, so
   * the same high-frequency field is heavily filtered here. */
  make_quad(&mesh_far, idx_far, pos_far, uv_far, 2.6, 1.5);
  object_init(&obj_far, &mesh_far, &mat_far);
  rot_far = mat4RotateY(0.95f);
  trans_far = mat4Translate((Vec3f){1.55f, -0.10f, -7.6f});
  model_far = mat4MultiplyM(&rot_far, &trans_far);
  entity_init(&ent_far, (Renderable *)&obj_far, model_far);

  /* Keep the child entities alive for the traversal via the root's Array. */
  kids[0] = ent_near;
  kids[1] = ent_far;
  memset(&empty_mesh, 0, sizeof empty_mesh);
  object_init(&dummy_obj, &empty_mesh, NULL);
  entity_init_children(&root, (Renderable *)&dummy_obj, mat4Identity(),
                       kids, 2);
  renderer_set_root_renderable(&renderer, (Renderable *)&root);

  if (renderer_render(&renderer) != OK) {
    fprintf(stderr, "demo: render failed\n");
    wave_field_destroy(field);
    memory_backend_free(&backend);
    return 1;
  }

  lit = count_nonbackground(backend.frame);
  printf("DEMO_RENDER lit_pixels=%ld wave_queries=%zu leaf_evaluations=%zu "
         "node_visits=%zu\n",
         lit, renderer.wave_queries, renderer.wave_leaf_evaluations,
         renderer.wave_node_visits);

  /* Stats rectangles from the projected panel corners / center. */
  {
    Vec3f origin = {0.0f, 0.0f, 0.0f};
    int cx, cy;
    project_point(&origin, model_near, proj, &cx, &cy);
    near_cx = cx;
    near_cy = cy;
  }
  /* Near rect is the projected quad box around its center, eroded away from
   * triangle edges so the energy measure reflects the painted field. */
  {
    int x0 = near_cx - 95, y0 = near_cy - 95;
    int x1 = near_cx + 95, y1 = near_cy + 95;
    hf_near = hf_energy(backend.frame, x0, y0, x1, y1);
  }
  for (k = 0; k < 4; ++k) {
    int sx, sy;
    project_point(&pos_far[k], model_far, proj, &sx, &sy);
    if (sx < far_x0) far_x0 = sx;
    if (sy < far_y0) far_y0 = sy;
    if (sx > far_x1) far_x1 = sx;
    if (sy > far_y1) far_y1 = sy;
  }
  /* Erode the far rect too: the slanted quad's silhouette edges would add
   * high-frequency energy unrelated to the filtered ripple field. */
  hf_far = hf_energy(backend.frame, far_x0 + 16, far_y0 + 16,
                     far_x1 - 16, far_y1 - 16);
  printf("DEMO_FILTER_STATS near_hf=%.3f far_hf=%.3f ratio=%.2f "
         "far_rect=[%d,%d,%d,%d]\n",
         hf_near, hf_far, hf_near / (hf_far + 1e-9), far_x0, far_y0,
         far_x1, far_y1);

  if (write_ppm(ppm_path, backend.frame) != 0) {
    wave_field_destroy(field);
    memory_backend_free(&backend);
    return 1;
  }
  printf("DEMO_PPM path=%s width=%d height=%d\n", ppm_path, DEMO_W, DEMO_H);

  /* The example's own content check: the scene must actually paint. */
  if (lit < 5000) {
    fprintf(stderr, "demo: only %ld non-background pixels\n", lit);
    wave_field_destroy(field);
    memory_backend_free(&backend);
    return 1;
  }
  /* The near panel keeps fine ripple energy; the far slanted panel is
   * footprint-filtered and must be visibly smoother. */
  if (!(hf_near > hf_far * 1.15)) {
    fprintf(stderr,
            "demo: filtering contrast check failed near=%.3f far=%.3f\n",
            hf_near, hf_far);
    wave_field_destroy(field);
    memory_backend_free(&backend);
    return 1;
  }

  wave_field_destroy(field);
  memory_backend_free(&backend);
  printf("DEMO_OK\n");
  return 0;
}
