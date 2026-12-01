#ifndef HALOO3D_REYES_H
#define HALOO3D_REYES_H

// Reyes-style preview of a moving bicubic Bezier patch with a thin lens.
//
// The plan is a parameterisation (a uniform micro-grid per patch, the
// maximum projected edge length of every micro-triangle edge, and copies of
// all camera / geometry data) prepared once.  It can then be reused for any
// number of exposure samples without changing the tessellation.
//
// All coordinates are already in camera space: x right, y up, looking down
// -z, with d = -z positive.  Control points are stored as [v][u][xyz] and
// the tensor-product cubic Bernstein surface interpolates them.  Texture
// coordinates are bilinearly interpolated from the four corners, ordered
// (0,0), (1,0), (1,1), (0,1).

#include "haloo3d.h"

#include <stddef.h>

// A bicubic tensor-product Bezier control net: 4 x 4 points, [v][u][xyz].
#define H3D_REYES_CTRL 16
#define H3D_REYES_CORNERS 4

// Perspective-correct interpolation values used by the standard textured
// submission path: u/z, v/z, 1/z.
#define H3D_REYES_INTERPOLANTS 3

typedef struct {
  // Control nets at the open and close ends of the shutter, [v][u][xyz].
  double open[H3D_REYES_CTRL][3];
  double close[H3D_REYES_CTRL][3];
  // Texture corners: (0,0), (1,0), (1,1), (0,1), each (u, v).
  double corners[H3D_REYES_CORNERS][2];
  // Borrowed framebuffer used as the texture.  Must stay alive until the
  // plan is freed.  Width and height must be powers of two (the library's
  // nearest-neighbour lookup masks with width-1/height-1).
  h3d_fb *texture;
} h3d_reyes_patch;

typedef struct {
  int width;
  int height;
  double focal_pixels;
  double focus_distance;
  double lens_radius;
  double near_distance;
  double far_distance;
} h3d_reyes_camera;

typedef struct {
  int max_edge_pixels;
  int max_vertices; // total number of stored parameter vertices, all patches
  int max_level;    // 0..12; each patch side has at most 2^max_level cells
} h3d_reyes_limits;

// One parameter vertex of the planned uniform grid.  `u` and `v` are the
// patch-local parameters in [0,1]; `block` identifies the source patch.
typedef struct {
  int block;
  double u;
  double v;
} h3d_reyes_vertex;

// One distinct micro-triangle edge.  a and b index h3d_reyes_plan.vertices.
// upper_bound is a conservative upper bound, in unrounded pixels, on
// max_{t in [0,1], |lens| <= lens_radius} |proj(A(t,lens)) -
// proj(B(t,lens))|.  Both endpoints use the same t and lens sample.
// Horizontals, verticals and the (0,0)-(1,1) diagonal of every cell are
// listed once; the diagonal is shared by the two micro-triangles in a cell.
typedef struct {
  int block;
  int a;
  int b;
  double upper_bound;
} h3d_reyes_edge;

typedef struct {
  int nu;    // cells along u (a power of two, <= 2^max_level)
  int nv;    // cells along v
  int vbase; // first index of this block in plan->vertices
} h3d_reyes_block;

// A prepared, self-contained plan.  It owns copies of the control nets,
// corners and camera; the texture is merely borrowed.  Treat the fields as
// read-only after h3d_reyes_plan_create().
typedef struct {
  h3d_reyes_camera camera;
  h3d_reyes_limits limits;

  int num_blocks;
  h3d_reyes_patch *patches; // owned copy of the input patches
  h3d_reyes_block *blocks;

  int num_vertices;
  h3d_reyes_vertex *vertices;

  int num_edges;
  h3d_reyes_edge *edges;

  double max_upper_bound;

  // Camera-space open and close positions for each parameter vertex,
  // 3 doubles per vertex (x, y, z), indexed like plan->vertices.  Internal
  // cache so rendering does not need to re-evaluate the Bezier net.
  double *vertex_open;
  double *vertex_close;
} h3d_reyes_plan;

// Build a plan.  Returns NULL on any invalid input or if the requested edge
// bound cannot be met within max_level / max_vertices.  On failure nothing
// is allocated and no previously created plan is touched.
h3d_reyes_plan *h3d_reyes_plan_create(const h3d_reyes_patch *patches,
                                      int patch_count,
                                      const h3d_reyes_camera *camera,
                                      const h3d_reyes_limits *limits);

// Free a plan.  Safe with NULL.  The borrowed textures are not freed.
void h3d_reyes_plan_free(h3d_reyes_plan *plan);

int h3d_reyes_plan_num_vertices(const h3d_reyes_plan *plan);
int h3d_reyes_plan_num_edges(const h3d_reyes_plan *plan);
double h3d_reyes_plan_max_upper_bound(const h3d_reyes_plan *plan);

// One exposure sample: shutter time and a point inside the lens disk.
typedef struct {
  double time;
  double lens_x;
  double lens_y;
} h3d_reyes_sample;

// Render an exposure.  `samples` must be non-empty; every sample must have
// time in [0,1] and lens_x^2 + lens_y^2 <= lens_radius^2.  `background` is
// three RGB values in [0,1].  The result is accumulated per sample with
// independent depth buffers, then:
//   out_rgb[3*(x + y*width) + c] = mean over samples of
//       covered ? visible_5bit_c / 31.0 : background[c]
// and only then quantised (nearest) into framebuffer, which must have the
// same width/height as the camera and a caller-provided buffer.  Returns 1
// on success, 0 on invalid arguments or allocation failure; on failure
// neither out_rgb nor framebuffer is modified.
int h3d_reyes_render(const h3d_reyes_plan *plan,
                     const h3d_reyes_sample *samples, int sample_count,
                     const double background[3], h3d_fb *framebuffer,
                     double *out_rgb);

#endif
