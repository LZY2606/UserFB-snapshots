// ufbx_cache_shutter.c -- Shutter exposure moments for geometry cache position channels.
//
// Computes transmittance-weighted mean world-space positions and symmetric 3x3
// motion covariances over a shutter interval, integrating analytically over the
// piecewise linear segments formed by cache frame times and shutter control
// points. Frames are read through the normal `ufbx_read_geometry_cache_vec3()`
// path, each needed frame at most once per evaluation, keeping only a sliding
// pair of frames in memory.

#include "ufbx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// Per-vertex accumulators for the weighted first and second moments.
typedef struct {
	double m1[3]; // < sum of `weight * position`
	double m2[6]; // < sum of `weight * outer(position, position)`: xx xy xz yy yz zz
} ufbxi_shutter_accum;

// Sliding two-frame cache over the channel frames, storing world-space positions.
typedef struct {
	const ufbx_cache_frame *frames;
	size_t num_vertices;
	ufbx_matrix local_to_world;
	ufbx_geometry_cache_data_opts opts;

	ufbx_vec3 *slot_data[2];
	size_t slot_frame[2];
	unsigned slot_tick[2];
	unsigned tick;

	int failed;
} ufbxi_shutter_frames;

static ufbx_vec3 ufbxi_shutter_transform(const ufbx_matrix *m, ufbx_vec3 p)
{
	ufbx_vec3 r;
	double x = (double)p.x, y = (double)p.y, z = (double)p.z;
	r.x = (ufbx_real)((double)m->m00 * x + (double)m->m01 * y + (double)m->m02 * z + (double)m->m03);
	r.y = (ufbx_real)((double)m->m10 * x + (double)m->m11 * y + (double)m->m12 * z + (double)m->m13);
	r.z = (ufbx_real)((double)m->m20 * x + (double)m->m21 * y + (double)m->m22 * z + (double)m->m23);
	return r;
}

// Fetch world-space positions of `frames[index]`, reading the underlying frame
// at most once per evaluation. Returns NULL on read failure.
static const ufbx_vec3 *ufbxi_shutter_frame(ufbxi_shutter_frames *sf, size_t index)
{
	for (int s = 0; s < 2; s++) {
		if (sf->slot_frame[s] == index) {
			sf->slot_tick[s] = ++sf->tick;
			return sf->slot_data[s];
		}
	}

	// Evict the least recently used slot.
	int s = sf->slot_tick[0] <= sf->slot_tick[1] ? 0 : 1;
	ufbx_vec3 *dst = sf->slot_data[s];
	if (ufbx_read_geometry_cache_vec3(&sf->frames[index], dst, sf->num_vertices, &sf->opts) != sf->num_vertices) {
		sf->failed = 1;
		return NULL;
	}
	for (size_t i = 0; i < sf->num_vertices; i++) {
		dst[i] = ufbxi_shutter_transform(&sf->local_to_world, dst[i]);
	}
	sf->slot_frame[s] = index;
	sf->slot_tick[s] = ++sf->tick;
	return dst;
}

ufbx_abi size_t ufbx_cache_shutter_moments_vec3(const ufbx_cache_channel *channel, const ufbx_matrix *local_to_world, const ufbx_cache_shutter_point *shutter, size_t num_shutter_points, ufbx_cache_shutter_moments *moments, size_t num_moments, const ufbx_geometry_cache_data_opts *user_opts)
{
	if (!channel || !local_to_world || !shutter || !moments) return 0;
	if (num_shutter_points < 2) return 0;

	// Only position channels are supported.
	if (channel->interpretation != UFBX_CACHE_INTERPRETATION_VERTEX_POSITION
		&& channel->interpretation != UFBX_CACHE_INTERPRETATION_POINTS) return 0;

	const ufbx_cache_frame *frames = channel->frames.data;
	size_t num_frames = channel->frames.count;
	if (!frames || num_frames == 0) return 0;

	// All frames must be vec3 position frames with a consistent vertex count.
	size_t num_vertices = frames[0].data_count;
	if (num_vertices == 0) return 0;
	for (size_t i = 0; i < num_frames; i++) {
		const ufbx_cache_frame *f = &frames[i];
		if (f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT
			&& f->data_format != UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE) return 0;
		if (f->data_count != num_vertices) return 0;
		if (!isfinite(f->time)) return 0;
		if (i > 0 && !(f->time > frames[i - 1].time)) return 0;
	}

	// The output slots must fit all vertices.
	if (num_moments < num_vertices) return 0;

	// Shutter curve: finite strictly increasing times, finite non-negative
	// weights and a non-zero total weight over the interval.
	double total_weight = 0.0;
	for (size_t i = 0; i < num_shutter_points; i++) {
		double t = shutter[i].time;
		double w = (double)shutter[i].weight;
		if (!isfinite(t) || !isfinite(w) || w < 0.0) return 0;
		if (i > 0) {
			if (!(t > shutter[i - 1].time)) return 0;
			total_weight += (t - shutter[i - 1].time) * 0.5 * ((double)shutter[i - 1].weight + w);
		}
	}
	if (!(total_weight > 0.0) || !isfinite(total_weight)) return 0;

	// The transform must be a finite affine matrix.
	for (size_t i = 0; i < 12; i++) {
		if (!isfinite((double)local_to_world->v[i])) return 0;
	}

	ufbxi_shutter_frames sf;
	memset(&sf, 0, sizeof(sf));
	sf.frames = frames;
	sf.num_vertices = num_vertices;
	sf.local_to_world = *local_to_world;
	if (user_opts) {
		sf.opts = *user_opts;
	}
	// Frame reads must produce plain positions regardless of caller blending opts.
	sf.opts.additive = false;
	sf.opts.use_weight = false;
	sf.slot_frame[0] = SIZE_MAX;
	sf.slot_frame[1] = SIZE_MAX;

	ufbxi_shutter_accum *accum = NULL;
	sf.slot_data[0] = (ufbx_vec3 *)malloc(num_vertices * sizeof(ufbx_vec3));
	sf.slot_data[1] = (ufbx_vec3 *)malloc(num_vertices * sizeof(ufbx_vec3));
	accum = (ufbxi_shutter_accum *)calloc(num_vertices, sizeof(ufbxi_shutter_accum));
	if (!sf.slot_data[0] || !sf.slot_data[1] || !accum) {
		free(sf.slot_data[0]);
		free(sf.slot_data[1]);
		free(accum);
		return 0;
	}

	const double t_begin = shutter[0].time;
	const double t_end = shutter[num_shutter_points - 1].time;

	// Walk the shutter interval in time order, splitting at every shutter
	// control point and cache frame time. Both the transmittance and the
	// position are linear within each resulting segment, so the products
	// `w*p` and `w*p*p` are polynomials of degree at most 3 and Simpson's
	// rule integrates them exactly.
	size_t si = 0; // < Shutter segment: shutter[si].time <= cur <= shutter[si+1].time
	size_t fj = 0; // < First frame with frames[fj].time > cur
	double cur = t_begin;
	double weight_sum = 0.0;
	while (fj < num_frames && !(frames[fj].time > cur)) fj++;

	while (cur < t_end) {
		double next = t_end;
		if (si + 1 < num_shutter_points && shutter[si + 1].time < next) next = shutter[si + 1].time;
		if (fj < num_frames && frames[fj].time < next) next = frames[fj].time;

		// Transmittance endpoints, linear within shutter segment `si`.
		double st0 = shutter[si].time, st1 = shutter[si + 1].time;
		double sw0 = (double)shutter[si].weight, sw1 = (double)shutter[si + 1].weight;
		double wa = sw0 + (sw1 - sw0) * (cur - st0) / (st1 - st0);
		double wb = sw0 + (sw1 - sw0) * (next - st0) / (st1 - st0);

		// Position endpoints, linear within a frame pair or constant when
		// clamped outside the frame range.
		const ufbx_vec3 *pos_a, *pos_b;
		double ra = 0.0, rb = 0.0;
		if (next <= frames[0].time) {
			pos_a = pos_b = ufbxi_shutter_frame(&sf, 0);
		} else if (cur >= frames[num_frames - 1].time) {
			pos_a = pos_b = ufbxi_shutter_frame(&sf, num_frames - 1);
		} else {
			size_t fi = fj - 1;
			double ft0 = frames[fi].time, ft1 = frames[fj].time;
			ra = (cur - ft0) / (ft1 - ft0);
			rb = (next - ft0) / (ft1 - ft0);
			pos_a = ufbxi_shutter_frame(&sf, fi);
			pos_b = pos_a ? ufbxi_shutter_frame(&sf, fj) : NULL;
		}
		if (!pos_a || !pos_b) break;

		double h = next - cur;
		double wm = 0.5 * (wa + wb);
		double c = h / 6.0;
		double ca = c * wa, cm = c * 4.0 * wm, cb = c * wb;
		weight_sum += c * (wa + 4.0 * wm + wb);

		ufbxi_shutter_accum *ac = accum;
		for (size_t v = 0; v < num_vertices; v++, ac++) {
			double ax = (double)pos_a[v].x, ay = (double)pos_a[v].y, az = (double)pos_a[v].z;
			double bx = ax + ((double)pos_b[v].x - ax) * rb;
			double by = ay + ((double)pos_b[v].y - ay) * rb;
			double bz = az + ((double)pos_b[v].z - az) * rb;
			ax += ((double)pos_b[v].x - ax) * ra;
			ay += ((double)pos_b[v].y - ay) * ra;
			az += ((double)pos_b[v].z - az) * ra;
			double mx = 0.5 * (ax + bx), my = 0.5 * (ay + by), mz = 0.5 * (az + bz);

			ac->m1[0] += ca * ax + cm * mx + cb * bx;
			ac->m1[1] += ca * ay + cm * my + cb * by;
			ac->m1[2] += ca * az + cm * mz + cb * bz;

			ac->m2[0] += ca * ax * ax + cm * mx * mx + cb * bx * bx;
			ac->m2[1] += ca * ax * ay + cm * mx * my + cb * bx * by;
			ac->m2[2] += ca * ax * az + cm * mx * mz + cb * bx * bz;
			ac->m2[3] += ca * ay * ay + cm * my * my + cb * by * by;
			ac->m2[4] += ca * ay * az + cm * my * mz + cb * by * bz;
			ac->m2[5] += ca * az * az + cm * mz * mz + cb * bz * bz;
		}

		cur = next;
		while (fj < num_frames && !(frames[fj].time > cur)) fj++;
		while (si + 1 < num_shutter_points && !(shutter[si + 1].time > cur)) si++;
	}

	size_t result = 0;
	if (!sf.failed && weight_sum > 0.0) {
		double inv_w = 1.0 / weight_sum;
		const ufbxi_shutter_accum *ac = accum;
		for (size_t v = 0; v < num_vertices; v++, ac++) {
			double cx = ac->m1[0] * inv_w;
			double cy = ac->m1[1] * inv_w;
			double cz = ac->m1[2] * inv_w;
			double xx = ac->m2[0] * inv_w - cx * cx;
			double xy = ac->m2[1] * inv_w - cx * cy;
			double xz = ac->m2[2] * inv_w - cx * cz;
			double yy = ac->m2[3] * inv_w - cy * cy;
			double yz = ac->m2[4] * inv_w - cy * cz;
			double zz = ac->m2[5] * inv_w - cz * cz;
			ufbx_cache_shutter_moments *out = &moments[v];
			out->center.x = (ufbx_real)cx;
			out->center.y = (ufbx_real)cy;
			out->center.z = (ufbx_real)cz;
			out->covariance[0] = (ufbx_real)xx;
			out->covariance[1] = (ufbx_real)xy;
			out->covariance[2] = (ufbx_real)xz;
			out->covariance[3] = (ufbx_real)xy;
			out->covariance[4] = (ufbx_real)yy;
			out->covariance[5] = (ufbx_real)yz;
			out->covariance[6] = (ufbx_real)xz;
			out->covariance[7] = (ufbx_real)yz;
			out->covariance[8] = (ufbx_real)zz;
		}
		result = num_vertices;
	}

	free(sf.slot_data[0]);
	free(sf.slot_data[1]);
	free(accum);
	return result;
}
