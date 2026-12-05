#ifndef UFBX_CACHE_SHUTTER_H
#define UFBX_CACHE_SHUTTER_H

#include "ufbx.h"

#ifdef __cplusplus
extern "C" {
#endif

// A single control point of the shutter transmittance curve.
// `time` is in seconds, points must be strictly increasing in time.
// `weight` is the non-negative transmittance, the first and last point
// define the shutter window.
typedef struct ufbx_shutter_point {
	double time;
	double weight;
} ufbx_shutter_point;

// Compute exposure-weighted position moments for every vertex of a
// geometry cache position channel over a shutter window.
//
// Vertex positions follow the ufbx geometry cache rules: adjacent cache
// frames are linearly interpolated at real times, and times before the
// first frame or after the last frame clamp to the corresponding endpoint.
// Transmittance is linearly interpolated between its control points. The
// integrand is split at every real junction of frame and shutter times and
// integrated analytically on each segment.
//
// For each vertex the exposure mean of the world-space position and the
// symmetric 3x3 covariance around that same mean are written to
// `out_mean` and `out_covariance` (caller-provided slots, `num_vertices`
// each). The fixed affine `local_to_world` maps cache positions to world.
//
// Every source frame used by one evaluation is read through the normal
// `ufbx_read_geometry_cache_vec3()` path exactly once; only two frame
// buffers are kept live. On any invalid input, unreadable frame, vertex
// count mismatch or allocation failure the function returns 0 and leaves
// the output slots untouched.
//
// `opts` may be NULL and is only used to forward file callbacks to the
// underlying geometry cache frame reads.
ufbx_abi size_t ufbx_geometry_cache_shutter_moments(
	const ufbx_cache_channel *channel,
	const ufbx_matrix *local_to_world,
	const ufbx_shutter_point *shutter,
	size_t num_shutter,
	size_t num_vertices,
	ufbx_vec3 *out_mean,
	ufbx_matrix *out_covariance,
	const ufbx_geometry_cache_data_opts *opts);

#ifdef __cplusplus
}
#endif

#endif
