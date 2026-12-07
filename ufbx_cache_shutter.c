// ufbx_cache_shutter.c
//
// Shutter moment integration for geometry cache position channels, see
// `ufbx_cache_sample_shutter_moments()` in `ufbx.h`.
//
// The transmission-weighted integrals are evaluated exactly by splitting the
// shutter interval at every real junction (cache frame times and shutter
// control points) and integrating the resulting piecewise linear products
// analytically, so no fixed-rate dense sampling is involved. Frames are read
// through the regular `ufbx_read_geometry_cache_vec3()` path walking forward
// in time, so each source frame is read at most once per evaluation and the
// working buffers hold at most two frames plus the per-vertex accumulators.

#include "ufbx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define UFBXI_SHUTTER_NO_FRAME ((size_t)-1)

static bool ufbxi_shutter_finite(double v)
{
	return isfinite(v) != 0;
}

// Validate the shutter curve and compute the total transmission weight.
static bool ufbxi_shutter_curve_weight(const ufbx_shutter_curve *curve, double *p_weight)
{
	if (curve->count < 2) return false;
	if (curve->times == NULL || curve->values == NULL) return false;
	const double *times = curve->times;
	const double *values = curve->values;
	if (!ufbxi_shutter_finite(times[0]) || !ufbxi_shutter_finite(values[0]) || values[0] < 0.0) return false;
	double weight = 0.0;
	for (size_t i = 1; i < curve->count; i++) {
		double t = times[i], v = values[i];
		if (!ufbxi_shutter_finite(t) || !ufbxi_shutter_finite(v)) return false;
		if (!(t > times[i - 1])) return false;
		if (v < 0.0) return false;
		weight += (t - times[i - 1]) * 0.5 * (values[i - 1] + v);
	}
	if (!(weight > 0.0) || !ufbxi_shutter_finite(weight)) return false;
	*p_weight = weight;
	return true;
}

ufbx_abi size_t ufbx_cache_sample_shutter_moments(const ufbx_cache_channel *channel,
	const ufbx_matrix *local_to_world, const ufbx_shutter_curve *shutter,
	ufbx_cache_shutter_moments *moments, size_t num_moments,
	const ufbx_geometry_cache_data_opts *user_opts)
{
	if (channel == NULL || local_to_world == NULL || shutter == NULL || moments == NULL) return 0;

	// The transform must be a finite affine matrix.
	for (size_t i = 0; i < 12; i++) {
		if (!ufbxi_shutter_finite((double)local_to_world->v[i])) return 0;
	}

	double total_weight = 0.0;
	if (!ufbxi_shutter_curve_weight(shutter, &total_weight)) return 0;

	// Only position channels with a consistent vertex count across all frames.
	if (channel->interpretation != UFBX_CACHE_INTERPRETATION_VERTEX_POSITION
		&& channel->interpretation != UFBX_CACHE_INTERPRETATION_POINTS) return 0;
	const size_t num_frames = channel->frames.count;
	const ufbx_cache_frame *frames = channel->frames.data;
	if (num_frames == 0 || frames == NULL) return 0;
	const size_t num_vertices = frames[0].data_count;
	if (num_vertices == 0) return 0;
	for (size_t i = 0; i < num_frames; i++) {
		const ufbx_cache_frame *f = &frames[i];
		if (f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT
			&& f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE) return 0;
		if (f->data_count != num_vertices) return 0;
		if (!ufbxi_shutter_finite(f->time)) return 0;
		if (i > 0 && !(f->time >= frames[i - 1].time)) return 0;
	}
	if (num_moments < num_vertices) return 0;

	// Copy the user data opts, forcing plain (non-additive, unweighted) reads.
	ufbx_geometry_cache_data_opts opts;
	if (user_opts) {
		opts = *user_opts;
	} else {
		memset(&opts, 0, sizeof(opts));
	}
	opts.additive = false;
	opts.use_weight = false;

	const double t_begin = shutter->times[0];
	const double t_end = shutter->times[shutter->count - 1];

	// Working buffers: junction times, two frames of positions, per-vertex
	// accumulators for the weighted position and outer product sums.
	double *junctions = (double *)malloc((shutter->count + num_frames) * sizeof(double));
	ufbx_vec3 *buf_lo = (ufbx_vec3 *)malloc(num_vertices * sizeof(ufbx_vec3));
	ufbx_vec3 *buf_hi = (ufbx_vec3 *)malloc(num_vertices * sizeof(ufbx_vec3));
	double *sum_pos = (double *)calloc(num_vertices * 3, sizeof(double));
	double *sum_cov = (double *)calloc(num_vertices * 6, sizeof(double));
	if (junctions == NULL || buf_lo == NULL || buf_hi == NULL || sum_pos == NULL || sum_cov == NULL) {
		free(junctions); free(buf_lo); free(buf_hi); free(sum_pos); free(sum_cov);
		return 0;
	}

	// Collect the junction times: The shutter interval endpoints plus all
	// shutter control points and cache frame times strictly inside it.
	size_t num_junctions = 0;
	junctions[num_junctions++] = t_begin;
	{
		size_t ci = 1, fi = 0;
		while (fi < num_frames && !(frames[fi].time > t_begin)) fi++;
		for (;;) {
			bool has_c = ci + 1 < shutter->count;
			bool has_f = fi < num_frames && frames[fi].time < t_end;
			if (!has_c && !has_f) break;
			double t;
			if (has_c && (!has_f || shutter->times[ci] <= frames[fi].time)) {
				t = shutter->times[ci++];
				if (has_f && frames[fi].time == t) fi++;
			} else {
				t = frames[fi].time;
				fi++;
			}
			if (t > junctions[num_junctions - 1]) junctions[num_junctions++] = t;
		}
	}
	junctions[num_junctions++] = t_end;

	const double f_first = frames[0].time;
	const double f_last = frames[num_frames - 1].time;

	size_t frame_lo = 0;
	size_t loaded_lo = UFBXI_SHUTTER_NO_FRAME, loaded_hi = UFBXI_SHUTTER_NO_FRAME;
	size_t curve_ix = 0;
	bool ok = true;

	for (size_t j = 0; j + 1 < num_junctions && ok; j++) {
		const double ja = junctions[j], jb = junctions[j + 1];
		const double h = jb - ja;
		if (!(h > 0.0)) continue;

		// Transmission at the segment endpoints, the shutter control pointer
		// walks forward as every control time is a junction.
		while (curve_ix + 2 < shutter->count && shutter->times[curve_ix + 1] <= ja) curve_ix++;
		const double ct0 = shutter->times[curve_ix], ct1 = shutter->times[curve_ix + 1];
		const double cv0 = shutter->values[curve_ix], cv1 = shutter->values[curve_ix + 1];
		double wa, wb;
		if (ct1 > ct0) {
			wa = cv0 + (cv1 - cv0) * (ja - ct0) / (ct1 - ct0);
			wb = cv0 + (cv1 - cv0) * (jb - ct0) / (ct1 - ct0);
		} else {
			wa = wb = cv0;
		}

		// Evaluation times clamped to the frame range, positions outside use
		// the respective end frame as in the regular sampling rules.
		double fa = ja, fb = jb;
		if (fa < f_first) fa = f_first;
		if (fb < f_first) fb = f_first;
		if (fa > f_last) fa = f_last;
		if (fb > f_last) fb = f_last;

		// Advance the frame interval so that it brackets both endpoints. As no
		// frame time lies strictly inside the segment this is always possible.
		if (num_frames > 1) {
			while (frame_lo + 1 < num_frames - 1 && frames[frame_lo + 1].time <= fa) frame_lo++;
		}
		const size_t want_lo = frame_lo;
		const size_t want_hi = num_frames > 1 ? frame_lo + 1 : frame_lo;

		// Load the needed frames, rotating the two frame buffers so that each
		// source frame is read at most once per evaluation.
		if (want_lo != loaded_lo && want_lo == loaded_hi) {
			ufbx_vec3 *tmp = buf_lo; buf_lo = buf_hi; buf_hi = tmp;
			loaded_hi = loaded_lo;
			loaded_lo = want_lo;
		}
		if (want_lo != loaded_lo) {
			if (ufbx_read_geometry_cache_vec3(&frames[want_lo], buf_lo, num_vertices, &opts) != num_vertices) {
				ok = false;
				break;
			}
			loaded_lo = want_lo;
		}
		if (want_hi != want_lo && want_hi != loaded_hi) {
			if (ufbx_read_geometry_cache_vec3(&frames[want_hi], buf_hi, num_vertices, &opts) != num_vertices) {
				ok = false;
				break;
			}
			loaded_hi = want_hi;
		}
		const ufbx_vec3 *pos_lo = buf_lo;
		const ufbx_vec3 *pos_hi = want_hi != want_lo ? buf_hi : buf_lo;

		double ta = 0.0, tb = 0.0;
		if (want_hi != want_lo) {
			const double dt = frames[want_hi].time - frames[want_lo].time;
			if (dt > 0.0) {
				ta = (fa - frames[want_lo].time) / dt;
				tb = (fb - frames[want_lo].time) / dt;
			}
		}

		// Moments of the linear transmission ramp over the segment:
		// m_k = integral of w(s) * s^k for s in [0,1].
		const double m0 = 0.5 * (wa + wb);
		const double m1 = (wa + 2.0 * wb) / 6.0;
		const double m2 = (wa + 3.0 * wb) / 12.0;

		for (size_t v = 0; v < num_vertices; v++) {
			const double lx = (double)pos_lo[v].x, ly = (double)pos_lo[v].y, lz = (double)pos_lo[v].z;
			const double hx = (double)pos_hi[v].x, hy = (double)pos_hi[v].y, hz = (double)pos_hi[v].z;
			const double ax = lx + (hx - lx) * ta;
			const double ay = ly + (hy - ly) * ta;
			const double az = lz + (hz - lz) * ta;
			const double dx = (hx - lx) * (tb - ta);
			const double dy = (hy - ly) * (tb - ta);
			const double dz = (hz - lz) * (tb - ta);

			double *s1 = sum_pos + v * 3;
			s1[0] += h * (m0 * ax + m1 * dx);
			s1[1] += h * (m0 * ay + m1 * dy);
			s1[2] += h * (m0 * az + m1 * dz);

			double *s2 = sum_cov + v * 6;
			s2[0] += h * (m0 * ax * ax + 2.0 * m1 * ax * dx + m2 * dx * dx);
			s2[1] += h * (m0 * ax * ay + m1 * (ax * dy + dx * ay) + m2 * dx * dy);
			s2[2] += h * (m0 * ax * az + m1 * (ax * dz + dx * az) + m2 * dx * dz);
			s2[3] += h * (m0 * ay * ay + 2.0 * m1 * ay * dy + m2 * dy * dy);
			s2[4] += h * (m0 * ay * az + m1 * (ay * dz + dy * az) + m2 * dy * dz);
			s2[5] += h * (m0 * az * az + 2.0 * m1 * az * dz + m2 * dz * dz);
		}
	}

	free(junctions);

	if (!ok) {
		free(buf_lo); free(buf_hi); free(sum_pos); free(sum_cov);
		return 0;
	}

	// Linear part and translation of the local-to-world transform.
	const double A[3][3] = {
		{ (double)local_to_world->m00, (double)local_to_world->m01, (double)local_to_world->m02 },
		{ (double)local_to_world->m10, (double)local_to_world->m11, (double)local_to_world->m12 },
		{ (double)local_to_world->m20, (double)local_to_world->m21, (double)local_to_world->m22 },
	};
	const double T[3] = {
		(double)local_to_world->m03, (double)local_to_world->m13, (double)local_to_world->m23,
	};

	const double inv_w = 1.0 / total_weight;
	for (size_t v = 0; v < num_vertices; v++) {
		const double *s1 = sum_pos + v * 3;
		const double *s2 = sum_cov + v * 6;
		const double mx = s1[0] * inv_w, my = s1[1] * inv_w, mz = s1[2] * inv_w;

		const double C[3][3] = {
			{ s2[0] * inv_w - mx * mx, s2[1] * inv_w - mx * my, s2[2] * inv_w - mx * mz },
			{ s2[1] * inv_w - mx * my, s2[3] * inv_w - my * my, s2[4] * inv_w - my * mz },
			{ s2[2] * inv_w - mx * mz, s2[4] * inv_w - my * mz, s2[5] * inv_w - mz * mz },
		};

		// World-space covariance: Cw = A * C * A^T, evaluated for the upper
		// triangle and mirrored to keep the result exactly symmetric.
		double cw[3][3];
		for (size_t i = 0; i < 3; i++) {
			for (size_t j = i; j < 3; j++) {
				double sum = 0.0;
				for (size_t k = 0; k < 3; k++) {
					for (size_t l = 0; l < 3; l++) {
						sum += A[i][k] * C[k][l] * A[j][l];
					}
				}
				cw[i][j] = sum;
				cw[j][i] = sum;
			}
		}

		ufbx_cache_shutter_moments *out = &moments[v];
		out->center_x = A[0][0] * mx + A[0][1] * my + A[0][2] * mz + T[0];
		out->center_y = A[1][0] * mx + A[1][1] * my + A[1][2] * mz + T[1];
		out->center_z = A[2][0] * mx + A[2][1] * my + A[2][2] * mz + T[2];
		out->cov_xx = cw[0][0]; out->cov_xy = cw[0][1]; out->cov_xz = cw[0][2];
		out->cov_yx = cw[1][0]; out->cov_yy = cw[1][1]; out->cov_yz = cw[1][2];
		out->cov_zx = cw[2][0]; out->cov_zy = cw[2][1]; out->cov_zz = cw[2][2];
	}

	free(buf_lo); free(buf_hi); free(sum_pos); free(sum_cov);
	return num_vertices;
}
