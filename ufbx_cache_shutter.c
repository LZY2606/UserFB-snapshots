#include "ufbx_cache_shutter.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// Analytic integral over one segment on which both the cache position
// p(s) and the shutter transmittance w(s) are affine functions of a local
// coordinate s in [0, 1]; `h` is the segment length in seconds:
//   p(s) = p0 + s * (p1 - p0)
//   w(s) = w0 + s * (w1 - w0)
// Cache positions are linear in time between two frames and transmittance
// is linear between shutter control points, so splitting the window at
// every frame/shutter junction leaves exactly this integrand per segment.
static void shutter_accumulate_segment(
	const ufbx_real *p0, const ufbx_real *p1,
	double w0, double w1, double h,
	double *restrict m1, double *restrict m2)
{
	// Per-unit-length moments of w(s) over s in [0,1]:
	//   I0 = integral w ds, I1 = integral w*s ds, I2 = integral w*s^2 ds
	const double i0 = 0.5 * (w0 + w1);
	if (i0 == 0.0) return;
	const double i1 = (1.0/6.0) * (w0 + 2.0*w1);
	const double i2 = (1.0/12.0) * (w0 + 3.0*w1);

	double dp[3];
	for (int k = 0; k < 3; k++) dp[k] = (double)p1[k] - (double)p0[k];

	for (int k = 0; k < 3; k++) {
		m1[k] += h * (i0 * (double)p0[k] + i1 * dp[k]);
	}
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			const double v =
				i0 * (double)p0[a] * (double)p0[b]
				+ i1 * ((double)p0[a] * dp[b] + dp[a] * (double)p0[b])
				+ i2 * dp[a] * dp[b];
			m2[a*3 + b] += h * v;
		}
	}
}

static int shutter_finite_vec3(const ufbx_vec3 *v)
{
	return isfinite(v->x) && isfinite(v->y) && isfinite(v->z);
}

static int shutter_finite_matrix(const ufbx_matrix *m)
{
	for (int i = 0; i < 12; i++) {
		if (!isfinite(m->v[i])) return 0;
	}
	return 1;
}

ufbx_abi size_t ufbx_geometry_cache_shutter_moments(
	const ufbx_cache_channel *channel,
	const ufbx_matrix *local_to_world,
	const ufbx_shutter_point *shutter,
	size_t num_shutter,
	size_t num_vertices,
	ufbx_vec3 *out_mean,
	ufbx_matrix *out_covariance,
	const ufbx_geometry_cache_data_opts *opts)
{
	if (!channel || !local_to_world || !shutter || !out_mean || !out_covariance) return 0;
	if (num_vertices == 0 || num_shutter < 2) return 0;
	if (!shutter_finite_matrix(local_to_world)) return 0;

	const size_t num_frames = channel->frames.count;
	const ufbx_cache_frame *frames = channel->frames.data;
	if (num_frames == 0 || !frames) return 0;

	// Only position channels with a consistent vertex count are supported.
	if (channel->interpretation != UFBX_CACHE_INTERPRETATION_POINTS &&
		channel->interpretation != UFBX_CACHE_INTERPRETATION_VERTEX_POSITION) {
		return 0;
	}

	// Validate the shutter curve: strictly increasing finite second
	// coordinates, non-negative finite transmittance, non-zero integral.
	double window_weight = 0.0;
	for (size_t i = 0; i < num_shutter; i++) {
		if (!isfinite(shutter[i].time) || !isfinite(shutter[i].weight)) return 0;
		if (shutter[i].weight < 0.0) return 0;
		if (i > 0) {
			if (!(shutter[i].time > shutter[i-1].time)) return 0;
			window_weight += 0.5 * (shutter[i].weight + shutter[i-1].weight)
				* (shutter[i].time - shutter[i-1].time);
		}
	}
	if (!(window_weight > 0.0)) return 0;

	// Validate every frame: sorted finite times, vec3 data, vertex counts
	// matching the provided output slots.
	for (size_t i = 0; i < num_frames; i++) {
		const ufbx_cache_frame *f = &frames[i];
		if (!isfinite(f->time) || !isfinite((double)f->scale_factor)) return 0;
		if (f->data_count != num_vertices) return 0;
		if (f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT &&
			f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE) {
			return 0;
		}
		if (f->data_encoding != UFBX_CACHE_DATA_ENCODING_LITTLE_ENDIAN &&
			f->data_encoding != UFBX_CACHE_DATA_ENCODING_BIG_ENDIAN) {
			return 0;
		}
		if (i > 0 && !(f->time > frames[i-1].time)) return 0;
	}

	const double t_begin = shutter[0].time;
	const double t_end = shutter[num_shutter - 1].time;

	// Merge the (already sorted) shutter and frame times inside the window
	// into a single strictly increasing junction list.
	double *junctions = (double*)malloc((num_shutter + num_frames + 2) * sizeof(double));
	// Two rolling frame buffers: requested frame indices advance
	// monotonically as consecutive pairs (j, j+1), so parity selects the
	// slot and each source frame is read at most once.
	ufbx_vec3 *frame_buf[2];
	frame_buf[0] = (ufbx_vec3*)malloc(num_vertices * sizeof(ufbx_vec3));
	frame_buf[1] = (ufbx_vec3*)malloc(num_vertices * sizeof(ufbx_vec3));
	double *m1 = (double*)calloc(num_vertices * 3, sizeof(double));
	double *m2 = (double*)calloc(num_vertices * 9, sizeof(double));
	size_t *read_once = (size_t*)calloc(num_frames, sizeof(size_t));
	// Staged results: the caller's output slots are only copied after the
	// whole evaluation validates, so any failure leaves them untouched.
	ufbx_vec3 *res_mean = (ufbx_vec3*)malloc(num_vertices * sizeof(ufbx_vec3));
	ufbx_matrix *res_cov = (ufbx_matrix*)malloc(num_vertices * sizeof(ufbx_matrix));
	size_t held[2] = { (size_t)-1, (size_t)-1 };

	size_t num_junctions = 0;
	int ok = 0;
	if (!junctions || !frame_buf[0] || !frame_buf[1] || !m1 || !m2 || !read_once
		|| !res_mean || !res_cov) goto cleanup;

	{
		size_t si = 0, fi = 0;
		junctions[num_junctions++] = t_begin;
		for (;;) {
			while (fi < num_frames && frames[fi].time <= t_begin) fi++;
			double next_shutter = (si + 1 < num_shutter) ? shutter[si+1].time : t_end;
			double next_frame = (fi < num_frames) ? frames[fi].time : t_end;
			double next = (next_shutter < next_frame) ? next_shutter : next_frame;
			if (next >= t_end) break;
			if (next > junctions[num_junctions-1]) junctions[num_junctions++] = next;
			if (next_shutter <= next_frame) si++;
			if (next_frame <= next_shutter) fi++;
		}
		if (junctions[num_junctions-1] != t_end) junctions[num_junctions++] = t_end;
	}

	// Read a source frame through the normal geometry cache path.
	#define ENSURE_FRAME(idx, out_buf) do { \
		const size_t _idx = (idx); \
		const size_t _slot = _idx & 1u; \
		if (held[_slot] != _idx) { \
			if (read_once[_idx] != 0) goto cleanup; \
			size_t _got = ufbx_read_geometry_cache_vec3( \
				&frames[_idx], frame_buf[_slot], num_vertices, opts); \
			if (_got != num_vertices) goto cleanup; \
			for (size_t _vi = 0; _vi < num_vertices; _vi++) { \
				if (!shutter_finite_vec3(&frame_buf[_slot][_vi])) goto cleanup; \
			} \
			read_once[_idx] = 1; \
			held[_slot] = _idx; \
		} \
		(out_buf) = frame_buf[_slot]; \
	} while (0)

	{
		size_t sp = 0;       // shutter interval [sp, sp+1]
		size_t j = 0;        // last frame with frame.time <= segment start
		const ufbx_vec3 *pa = NULL, *pb = NULL;

		for (size_t q = 0; q + 1 < num_junctions; q++) {
			const double ta = junctions[q];
			const double tb = junctions[q+1];
			if (!(tb > ta)) continue;

			while (sp + 1 < num_shutter && shutter[sp+1].time <= ta) sp++;
			while (j + 1 < num_frames && frames[j+1].time <= ta) j++;

			// Transmittance linearly interpolated on its control interval.
			const double sd = shutter[sp+1].time - shutter[sp].time;
			const double ua = (ta - shutter[sp].time) / sd;
			const double ub = (tb - shutter[sp].time) / sd;
			const double w0 = shutter[sp].weight
				+ ua * (shutter[sp+1].weight - shutter[sp].weight);
			const double w1 = shutter[sp].weight
				+ ub * (shutter[sp+1].weight - shutter[sp].weight);
			const double h = tb - ta;

			// Clamp to the endpoint frames outside the sampled range;
			// inside, interpolate the bracketing frame pair.
			if (tb <= frames[0].time) {
				ENSURE_FRAME(0, pa);
				for (size_t v = 0; v < num_vertices; v++) {
					shutter_accumulate_segment(
						&pa[v].x, &pa[v].x, w0, w1, h,
						m1 + v*3, m2 + v*9);
				}
			} else if (ta >= frames[num_frames-1].time) {
				ENSURE_FRAME(num_frames - 1, pa);
				for (size_t v = 0; v < num_vertices; v++) {
					shutter_accumulate_segment(
						&pa[v].x, &pa[v].x, w0, w1, h,
						m1 + v*3, m2 + v*9);
				}
			} else {
				ENSURE_FRAME(j, pa);
				ENSURE_FRAME(j + 1, pb);
				const double span = frames[j+1].time - frames[j].time;
				const double fa = (ta - frames[j].time) / span;
				const double fb = (tb - frames[j].time) / span;
				for (size_t v = 0; v < num_vertices; v++) {
					ufbx_real p0[3], p1[3];
					for (int k = 0; k < 3; k++) {
						const double a = (double)pa[v].v[k];
						const double b = (double)pb[v].v[k];
						p0[k] = (ufbx_real)(a + fa * (b - a));
						p1[k] = (ufbx_real)(a + fb * (b - a));
					}
					shutter_accumulate_segment(
						p0, p1, w0, w1, h, m1 + v*3, m2 + v*9);
				}
			}
		}
	}

	#undef ENSURE_FRAME

	// Every frame that was needed was read exactly once.
	for (size_t i = 0; i < num_frames; i++) {
		if (read_once[i] > 1) goto cleanup;
	}

	// Normalize moments and apply the fixed local-to-world affine. Outputs
	// are only written after all accumulation succeeded, so failed calls
	// leave the caller's slots untouched.
	const ufbx_matrix *m = local_to_world;
	const double inv_w = 1.0 / window_weight;
	for (size_t v = 0; v < num_vertices; v++) {
		double *acc1 = m1 + v*3;
		double *acc2 = m2 + v*9;

		double local_mean[3];
		for (int k = 0; k < 3; k++) {
			local_mean[k] = acc1[k] * inv_w;
			if (!isfinite(local_mean[k])) goto cleanup;
		}

		double local_cov[9];
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) {
				local_cov[a*3+b] = acc2[a*3+b] * inv_w
					- local_mean[a] * local_mean[b];
			}
		}
		// Force exact symmetry of the covariance.
		for (int a = 0; a < 3; a++) {
			for (int b = a + 1; b < 3; b++) {
				double s = 0.5 * (local_cov[a*3+b] + local_cov[b*3+a]);
				local_cov[a*3+b] = local_cov[b*3+a] = s;
			}
		}

		// ufbx_matrix stores columns: M[row][col] = v[col*3+row],
		// translation is cols[3].
		double world_mean[3], world_cov[9] = { 0 };
		for (int r = 0; r < 3; r++) {
			world_mean[r] = m->v[9 + r];
			for (int c = 0; c < 3; c++) {
				world_mean[r] += m->v[c*3 + r] * local_mean[c];
			}
		}
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) {
				double val = 0.0;
				for (int k = 0; k < 3; k++) {
					for (int l = 0; l < 3; l++) {
						val += m->v[k*3+r] * local_cov[k*3+l] * m->v[l*3+c];
					}
				}
				world_cov[r*3+c] = val;
			}
		}
		for (int a = 0; a < 3; a++) {
			for (int b = a + 1; b < 3; b++) {
				double s = 0.5 * (world_cov[a*3+b] + world_cov[b*3+a]);
				world_cov[a*3+b] = world_cov[b*3+a] = s;
			}
		}

		res_mean[v].x = (ufbx_real)world_mean[0];
		res_mean[v].y = (ufbx_real)world_mean[1];
		res_mean[v].z = (ufbx_real)world_mean[2];
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) {
				res_cov[v].v[c*3+r] = (ufbx_real)world_cov[r*3+c];
			}
		}
		res_cov[v].v[9] = res_cov[v].v[10] = res_cov[v].v[11] = 0.0f;

		if (!shutter_finite_vec3(&res_mean[v])) goto cleanup;
		for (int k = 0; k < 9; k++) {
			if (!isfinite((double)res_cov[v].v[k])) goto cleanup;
		}
	}

	// All vertices validated: commit the staged results to the outputs.
	for (size_t v = 0; v < num_vertices; v++) {
		out_mean[v] = res_mean[v];
		out_covariance[v] = res_cov[v];
	}

	ok = 1;
cleanup:
	free(junctions);
	free(frame_buf[0]);
	free(frame_buf[1]);
	free(m1);
	free(m2);
	free(read_once);
	free(res_mean);
	free(res_cov);
	return ok ? num_vertices : 0;
}
