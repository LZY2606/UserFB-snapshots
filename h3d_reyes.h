#ifndef __H3D_REYES_H
#define __H3D_REYES_H

// Reyes-style preview of a moving, defocused bicubic Bezier surface patch.
//
// A plan owns copies of the geometry, camera and limit data. The caller may
// free the input control nets after a successful plan is created. The
// h3d_fb texture is only borrowed: the caller must keep it alive until the
// plan is freed (and until every render call has returned).
//
// The plan covers the entire shutter interval t in [0,1] and the whole
// continuous lens disk. A patch is only subdivided according to the projected
// difference of the two ends of a micro-edge at the *same* shutter time and
// the *same* lens point. A defocused point may sweep dozens of pixels while a
// short edge next to it stays short; swept extents of individual endpoints are
// never subtracted to guess a bound.

#include "haloo3d.h"
#include "haloo3d_3d.h"

// Surface control points are [v][u][xyz].  The control net at shutter time t
// is open + t * (close - open).  The surface is a cubic Bernstein tensor
// product.  uv[] holds the four corner uvs in the order (0,0), (1,0), (1,1),
// (0,1); uv is bilinear between them over the patch parameter domain.
typedef struct {
  const hfloat_t *open;  // [4][4][3]
  const hfloat_t *close; // [4][4][3]
  hfloat_t uv[4][2];
} h3d_reyes_patch;

// Camera and thin-lens description.  Coordinates are in camera space: x right,
// y up, looking down -z, d = -z.  Projection is
//   sx = width/2  + F * ((x-lx)/d + lx/focus_distance)
//   sy = height/2 - F * ((y-ly)/d + ly/focus_distance)
// with F = focal_pixels and lx^2 + ly^2 <= lens_radius^2.
typedef struct {
  int width;
  int height;
  hfloat_t focal_pixels;
  hfloat_t focus_distance;
  hfloat_t lens_radius;
  hfloat_t near_distance;
  hfloat_t far_distance;
} h3d_reyes_camera;

// Planning limits.  max_edge_pixels is the projected micro-edge length bound.
// nu and nv are powers of two no larger than 2^max_level.  max_vertices is
// checked against the sum of the *actually stored* parametric vertices of all
// blocks.
typedef struct {
  hfloat_t max_edge_pixels;
  int max_vertices;
  int max_level;
} h3d_reyes_limits;

typedef struct h3d_reyes_plan h3d_reyes_plan;

// One exposure sample.  time must be in [0,1] and the lens point must satisfy
// lens_x^2 + lens_y^2 <= lens_radius^2.
typedef struct {
  hfloat_t time;
  hfloat_t lens_x;
  hfloat_t lens_y;
} h3d_reyes_sample;

// A generated micro-triangle edge.  block indexes the plan's blocks in input
// order, source_patch is the caller's original patch index.  half is 0 for
// the (00,10,11) triangle of a cell and 1 for (00,01,11).  edge is 0..2 in
// that triangle.  u0/v0 and u1/v1 are the parametric endpoints.  bound is an
// upper bound on the maximum projected length over all shutter times and all
// lens points, with both endpoints sharing the same time and lens point.
typedef struct {
  int block;
  int source_patch;
  int cell_u;
  int cell_v;
  int half;
  int edge;
  hfloat_t u0;
  hfloat_t v0;
  hfloat_t u1;
  hfloat_t v1;
  hfloat_t bound;
} h3d_reyes_edge;

// ---------------------------------------------------------------------------
// Planning
// ---------------------------------------------------------------------------
// Create a plan.  On success returns 0 and stores the new plan in *out.  On
// failure returns nonzero, *out is left untouched, and any plan previously
// created remains fully valid.  All parameters are validated: camera sizes,
// finite positive focal/focus/near/far, near < far, lens radius, limits,
// finite control points, every endpoint control point's d inside
// [near_distance, far_distance], finite corner uvs, and a non-empty texture
// with power-of-two dimensions.
int h3d_reyes_plan_create(h3d_reyes_plan **out, const h3d_reyes_patch *patches,
                          int num_patches, const h3d_reyes_camera *camera,
                          const h3d_reyes_limits *limits, h3d_fb *texture);

void h3d_reyes_plan_free(h3d_reyes_plan *plan);

int h3d_reyes_plan_block_count(const h3d_reyes_plan *plan);
long h3d_reyes_plan_vertex_count(const h3d_reyes_plan *plan);

// Stored parametric grid of a block: nu, nv (powers of two, each at most
// 2^max_level), the source patch index, and the total number of parametric
// vertices (nu+1)*(nv+1).  Each stored vertex keeps its own parametric (u,v);
// the texture uv is derived separately by bilinear interpolation of the four
// corner uvs.  Returns nonzero for an out-of-range block.
int h3d_reyes_plan_grid(const h3d_reyes_plan *plan, int block, int *nu, int *nv,
                        int *source_patch, int *num_vertices);

// Parametric u/v of a stored vertex, row-major [v][u].  Returns nonzero if the
// vertex is out of range or the plan is NULL.
int h3d_reyes_plan_vertex_uv(const h3d_reyes_plan *plan, int block, int iu,
                             int iv, hfloat_t uv[2]);

// All generated micro-triangle edges, in block/cell/half/edge order.  Returns
// the number of edges, or -1 if the plan is NULL.  A shared diagonal is
// reported once for each of the two triangles that use it.
long h3d_reyes_plan_edge_count(const h3d_reyes_plan *plan);
int h3d_reyes_plan_edge_get(const h3d_reyes_plan *plan, long index,
                            h3d_reyes_edge *out);

// Convenience: largest stored micro-edge bound (0 if there are no edges).
int h3d_reyes_plan_max_bound(const h3d_reyes_plan *plan, hfloat_t *out);

// Evaluate the owned surface point at patch parameters (u,v) and shutter time
// t, in camera space.  Returns nonzero on an out-of-range block or non-finite
// parameters.  Useful for independent reference implementations after the
// caller's input control nets have been freed.
int h3d_reyes_plan_eval_point(const h3d_reyes_plan *plan, int block, hfloat_t u,
                              hfloat_t v, hfloat_t time, hfloat_t out_xyz[3]);

// The plan's owned offscreen A1R5G5B5 framebuffer (width/height match the
// camera).  It holds the last successful render's quantized average; its depth
// buffer is scratch space.  Returns NULL for a NULL plan.
h3d_fb *h3d_reyes_plan_framebuffer(h3d_reyes_plan *plan);

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------
// Render one exposure into out_rgb, which must hold width*height*3 doubles.
// Each sample is rasterized independently: its depth buffer is cleared, its
// background is the caller's RGB, and nearer surfaces win (strict greater
// comparison; ties keep the first submission).  The per-sample visible 5-bit
// RGB values are divided by 31 and averaged equally over samples; a pixel left
// uncovered in a sample contributes the continuous background RGB.  Only at the
// end is the average rounded to the nearest integer and written into the
// plan's owned A1R5G5B5 framebuffer (see h3d_reyes_plan_framebuffer()); the
// borrowed texture is never written.
//
// All samples are validated before either output is touched, so invalid
// samples never leave a half-written image.  Returns nonzero on invalid plan,
// texture, samples, background, or allocation failure.
int h3d_reyes_render(h3d_reyes_plan *plan, const h3d_reyes_sample *samples,
                     int num_samples, const hfloat_t background[3],
                     double *out_rgb);

#endif
