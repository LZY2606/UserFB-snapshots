// Camera shutter exposure moments for geometry cache vertex positions.
//
// Given a position channel (`ufbx_cache_channel`), a fixed local-to-world
// affine transform and a shutter transmission curve, compute for every vertex
// the transmission-weighted mean of its world-space position over the shutter
// interval and the symmetric 3x3 covariance of that position about the same
// mean.
//
// The position at an arbitrary time follows the normal geometry cache rules:
// adjacent cache frames are linearly interpolated by their actual (non-uniform)
// times and times before the first frame or after the last frame clamp to the
// corresponding endpoint frame. Transmission is linearly interpolated between
// its control points. Cache frames and shutter control points are generally
// not aligned, so the integral is evaluated piecewise between every real
// boundary time (frame times and control point times).
//
// Frames are read through the regular geometry cache frame path
// (`ufbx_read_geometry_cache_vec3()`), which also applies the mirror and scale
// factors recorded in the frame metadata. Each source frame used by the
// evaluation is read at most once and frames are streamed in time order, so
// the working set is proportional to the vertex count, not to the number of
// frames that fall inside the shutter.

#include "ufbx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define UFBXI_CACHE_SHUTTER_SLOTS 2

typedef struct ufbxi_cache_shutter_accum {
	double weight;
	double position[3];
	double outer[3][3];
} ufbxi_cache_shutter_accum;

typedef struct ufbxi_cache_shutter_slot {
	const ufbx_cache_frame *frame;
	size_t index;
	ufbx_vec3 *vertices; // `vertex_count` entries, after mirror/scale
	bool valid;
} ufbxi_cache_shutter_slot;

// Accumulate the exact integral over one piece where both the position and the
// transmission are linear in time.
//   u(s) = u0 + du * s,  w(s) = w0 + wd * s,  s in [0, 1],  piece length `dt`
//   weight   += dt * \int w ds
//   position += dt * \int w u ds
//   outer    += dt * \int w u u^T ds
static void ufbxi_cache_shutter_accumulate_piece(ufbxi_cache_shutter_accum *acc,
	const double u0[3], const double du[3], double dt, double w0, double wd)
{
	// \int_0^1 w ds = w0 + wd / 2
	double m0 = w0 + wd * 0.5;
	// \int_0^1 s w ds = w0 / 2 + wd / 3
	double m1 = w0 * 0.5 + wd / 3.0;
	// \int_0^1 s^2 w ds = w0 / 3 + wd / 4
	double m2 = w0 / 3.0 + wd * 0.25;

	acc->weight += dt * m0;
	for (size_t i = 0; i < 3; i++) {
		acc->position[i] += dt * (u0[i] * m0 + du[i] * m1);
	}
	for (size_t i = 0; i < 3; i++) {
		for (size_t j = 0; j < 3; j++) {
			double value = u0[i] * u0[j] * m0;
			value += (u0[i] * du[j] + du[i] * u0[j]) * m1;
			value += du[i] * du[j] * m2;
			acc->outer[i][j] += dt * value;
		}
	}
}

static ufbx_vec3 ufbxi_cache_shutter_lerp(ufbx_vec3 a, ufbx_vec3 b, double t)
{
	ufbx_vec3 r;
	r.x = (ufbx_real)((double)a.x + ((double)b.x - (double)a.x) * t);
	r.y = (ufbx_real)((double)a.y + ((double)b.y - (double)a.y) * t);
	r.z = (ufbx_real)((double)a.z + ((double)b.z - (double)a.z) * t);
	return r;
}

// Search the cache interval containing `time`, assuming
// `frames[0].time <= time < frames[count-1].time`. Returns the index `lo`
// with `frames[lo].time <= time < frames[lo+1].time`.
static size_t ufbxi_cache_shutter_find_interval(const ufbx_cache_frame *frames, size_t count, double time)
{
	size_t begin = 0, end = count - 1;
	while (end - begin >= 2) {
		size_t mid = begin + (end - begin) / 2;
		if (frames[mid].time <= time) {
			begin = mid;
		} else {
			end = mid;
		}
	}
	return begin;
}

static size_t ufbxi_cache_shutter_find_slot(const ufbxi_cache_shutter_slot *slots,
	size_t num_slots, size_t index)
{
	for (size_t i = 0; i < num_slots; i++) {
		if (slots[i].valid && slots[i].index == index) return i;
	}
	return SIZE_MAX;
}

// Ensure the frame at `index` is loaded, reading it at most once per evaluation.
// Returns the slot holding it or SIZE_MAX on a read error.
static size_t ufbxi_cache_shutter_load_frame(ufbxi_cache_shutter_slot *slots,
	size_t num_slots, const ufbx_cache_frame *frames, size_t index,
	size_t vertex_count, const ufbx_geometry_cache_data_opts *read_opts)
{
	size_t existing = ufbxi_cache_shutter_find_slot(slots, num_slots, index);
	if (existing != SIZE_MAX) return existing;

	size_t slot = SIZE_MAX;
	for (size_t i = 0; i < num_slots; i++) {
		if (!slots[i].valid) { slot = i; break; }
	}
	if (slot == SIZE_MAX) {
		// Evict the slot with the smallest index: access indices advance
		// monotonically, so that frame can never be needed again.
		slot = 0;
		for (size_t i = 1; i < num_slots; i++) {
			if (slots[i].index < slots[slot].index) slot = i;
		}
	}

	size_t got = ufbx_read_geometry_cache_vec3(&frames[index], slots[slot].vertices,
		vertex_count, read_opts);
	if (got != vertex_count) {
		slots[slot].valid = false;
		slots[slot].frame = NULL;
		return SIZE_MAX;
	}
	slots[slot].frame = &frames[index];
	slots[slot].index = index;
	slots[slot].valid = true;
	return slot;
}

ufbx_abi size_t ufbx_cache_shutter_moments_vec3(
	const ufbx_cache_channel *channel,
	const ufbx_matrix *local_to_world,
	const ufbx_cache_shutter_curve *shutter,
	ufbx_cache_shutter_moment *moments, size_t num_vertices,
	const ufbx_cache_shutter_moments_opts *opts)
{
	if (!channel || !channel->frames.data || channel->frames.count == 0) return 0;
	if (!local_to_world || !shutter || !moments || num_vertices == 0) return 0;

	// Validate the shutter curve. The integral must carry non-zero weight.
	if (!shutter->times || !shutter->transmission) return 0;
	if (shutter->num_control_points < 2) return 0;
	double integral = 0.0;
	for (size_t i = 0; i < shutter->num_control_points; i++) {
		double transmission = (double)shutter->transmission[i];
		if (!isfinite(shutter->times[i])) return 0;
		if (!isfinite(transmission) || transmission < 0.0) return 0;
		if (i > 0) {
			double dt = shutter->times[i] - shutter->times[i - 1];
			if (!(dt > 0.0)) return 0;
			integral += dt * (transmission + (double)shutter->transmission[i - 1]) * 0.5;
		}
	}
	if (!(integral > 0.0) || !isfinite(integral)) return 0;

	// Validate the fixed affine transform.
	for (size_t i = 0; i < 12; i++) {
		if (!isfinite((double)local_to_world->v[i])) return 0;
	}

	// Only position channels with a consistent vertex count are supported.
	if (channel->interpretation != UFBX_CACHE_INTERPRETATION_VERTEX_POSITION
		&& channel->interpretation != UFBX_CACHE_INTERPRETATION_POINTS) return 0;

	const ufbx_cache_frame *frames = channel->frames.data;
	size_t num_frames = channel->frames.count;
	size_t vertex_count = (size_t)frames[0].data_count;
	if (vertex_count == 0) return 0;
	for (size_t i = 0; i < num_frames; i++) {
		if ((size_t)frames[i].data_count != vertex_count) return 0;
		if (frames[i].data_format != UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT
			&& frames[i].data_format != UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE) return 0;
		if (i > 0 && !(frames[i].time > frames[i - 1].time)) return 0;
	}
	if (num_vertices < vertex_count) return 0; // Not enough output slots

	ufbxi_cache_shutter_accum *accum = (ufbxi_cache_shutter_accum *)malloc(vertex_count * sizeof(ufbxi_cache_shutter_accum));
	ufbxi_cache_shutter_slot slots[UFBXI_CACHE_SHUTTER_SLOTS];
	for (size_t i = 0; i < UFBXI_CACHE_SHUTTER_SLOTS; i++) {
		slots[i].frame = NULL;
		slots[i].index = 0;
		slots[i].valid = false;
		slots[i].vertices = (ufbx_vec3 *)malloc(vertex_count * sizeof(ufbx_vec3));
	}
	bool allocated = accum != NULL;
	for (size_t i = 0; i < UFBXI_CACHE_SHUTTER_SLOTS; i++) {
		if (!slots[i].vertices) allocated = false;
	}
	if (!allocated) {
		for (size_t i = 0; i < UFBXI_CACHE_SHUTTER_SLOTS; i++) free(slots[i].vertices);
		free(accum);
		return 0;
	}
	memset(accum, 0, vertex_count * sizeof(ufbxi_cache_shutter_accum));

	ufbx_geometry_cache_data_opts read_opts;
	memset(&read_opts, 0, sizeof(read_opts));
	if (opts) read_opts.open_file_cb = opts->open_file_cb;

	double t_start = shutter->times[0];
	double t_end = shutter->times[shutter->num_control_points - 1];

	// Position state: either a constant endpoint frame or an interpolated pair.
	enum { POS_CONST, POS_INTERP } pos_mode;
	size_t const_index = 0, pos_lo = 0, pos_hi = 0;
	if (num_frames == 1) {
		pos_mode = POS_CONST;
		const_index = 0;
	} else if (t_start < frames[0].time) {
		pos_mode = POS_CONST;
		const_index = 0;
	} else if (t_start >= frames[num_frames - 1].time) {
		pos_mode = POS_CONST;
		const_index = num_frames - 1;
	} else {
		pos_mode = POS_INTERP;
		pos_lo = ufbxi_cache_shutter_find_interval(frames, num_frames, t_start);
		pos_hi = pos_lo + 1;
	}

	// Transmission control segment containing the current time.
	size_t control_lo = 0;
	while (control_lo + 1 < shutter->num_control_points
		&& shutter->times[control_lo + 1] <= t_start) {
		control_lo++;
	}

	bool ok = true;
	double total_weight = 0.0;
	double time = t_start;

	while (ok && time < t_end) {
		double piece_end = t_end;

		// Next cache frame boundary (if we are not clamped to the last frame).
		double frame_boundary = 0.0;
		bool have_frame_boundary = false;
		// `POS_CONST` at index 0 (or a single frame) is only used before the
		// first frame; for a single frame there is no following boundary.
		if (pos_mode == POS_CONST) {
			if (const_index == 0 && num_frames > 1 && time < frames[0].time) {
				frame_boundary = frames[0].time;
				have_frame_boundary = true;
			}
		} else {
			frame_boundary = frames[pos_hi].time;
			have_frame_boundary = true;
		}
		if (have_frame_boundary && frame_boundary < piece_end) {
			piece_end = frame_boundary;
		}

		// Next shutter control point boundary.
		double control_boundary = 0.0;
		bool have_control_boundary = false;
		if (control_lo + 1 < shutter->num_control_points) {
			control_boundary = shutter->times[control_lo + 1];
			have_control_boundary = true;
			if (control_boundary < piece_end) {
				piece_end = control_boundary;
			}
		}

		if (!(piece_end > time)) {
			// Degenerate boundary; refuse to spin.
			ok = false;
			break;
		}

		// Transmission over the piece: w(s) = w0 + wd * s.
		double c0 = shutter->times[control_lo];
		double c1 = shutter->times[control_lo + 1];
		double v0 = (double)shutter->transmission[control_lo];
		double v1 = (double)shutter->transmission[control_lo + 1];
		double slope = (v1 - v0) / (c1 - c0);
		double dt = piece_end - time;
		double w0 = v0 + slope * (time - c0);
		double wd = slope * dt;

		if (pos_mode == POS_INTERP) {
			size_t slot_lo = ufbxi_cache_shutter_load_frame(slots, UFBXI_CACHE_SHUTTER_SLOTS,
				frames, pos_lo, vertex_count, &read_opts);
			if (slot_lo == SIZE_MAX) { ok = false; break; }
			size_t slot_hi = ufbxi_cache_shutter_load_frame(slots, UFBXI_CACHE_SHUTTER_SLOTS,
				frames, pos_hi, vertex_count, &read_opts);
			if (slot_hi == SIZE_MAX) { ok = false; break; }

			double dur = frames[pos_hi].time - frames[pos_lo].time;
			double rel0 = (time - frames[pos_lo].time) / dur;
			double rel1 = (piece_end - frames[pos_lo].time) / dur;
			for (size_t v = 0; v < vertex_count; v++) {
				ufbx_vec3 p0 = ufbxi_cache_shutter_lerp(slots[slot_lo].vertices[v],
					slots[slot_hi].vertices[v], rel0);
				ufbx_vec3 p1 = ufbxi_cache_shutter_lerp(slots[slot_lo].vertices[v],
					slots[slot_hi].vertices[v], rel1);
				double u0[3] = { (double)p0.x, (double)p0.y, (double)p0.z };
				double du[3] = { (double)p1.x - u0[0], (double)p1.y - u0[1], (double)p1.z - u0[2] };
				ufbxi_cache_shutter_accumulate_piece(&accum[v], u0, du, dt, w0, wd);
			}
		} else {
			size_t slot = ufbxi_cache_shutter_load_frame(slots, UFBXI_CACHE_SHUTTER_SLOTS,
				frames, const_index, vertex_count, &read_opts);
			if (slot == SIZE_MAX) { ok = false; break; }
			for (size_t v = 0; v < vertex_count; v++) {
				ufbx_vec3 c = slots[slot].vertices[v];
				double u0[3] = { (double)c.x, (double)c.y, (double)c.z };
				double du[3] = { 0.0, 0.0, 0.0 };
				ufbxi_cache_shutter_accumulate_piece(&accum[v], u0, du, dt, w0, wd);
			}
		}
		total_weight += dt * (w0 + wd * 0.5);

		// Advance past the boundary that ended this piece.
		if (have_control_boundary && piece_end == control_boundary) {
			control_lo++;
		}
		if (have_frame_boundary && piece_end == frame_boundary) {
			if (pos_mode == POS_CONST) {
				pos_mode = POS_INTERP;
				pos_lo = 0;
				pos_hi = 1;
			} else {
				pos_lo = pos_hi;
				if (pos_hi + 1 < num_frames) {
					pos_hi++;
				} else {
					pos_mode = POS_CONST;
					const_index = num_frames - 1;
				}
			}
		}

		time = piece_end;
	}

	if (ok && (!(total_weight > 0.0) || !isfinite(total_weight))) ok = false;

	if (ok) {
		// Rows of the affine transform: A[i][j] = v[j*3 + i], translation v[9..11].
		double a[3][3], b[3];
		for (size_t i = 0; i < 3; i++) {
			for (size_t j = 0; j < 3; j++) a[i][j] = (double)local_to_world->v[j * 3 + i];
			b[i] = (double)local_to_world->v[9 + i];
		}

		for (size_t v = 0; v < vertex_count; v++) {
			ufbxi_cache_shutter_accum *acc = &accum[v];
			double w = acc->weight;
			double mean[3];
			for (size_t i = 0; i < 3; i++) mean[i] = acc->position[i] / w;

			double cov[3][3];
			for (size_t i = 0; i < 3; i++) {
				for (size_t j = 0; j < 3; j++) {
					cov[i][j] = acc->outer[i][j] / w - mean[i] * mean[j];
				}
			}

			ufbx_vec3 center;
			center.x = (ufbx_real)(a[0][0] * mean[0] + a[0][1] * mean[1] + a[0][2] * mean[2] + b[0]);
			center.y = (ufbx_real)(a[1][0] * mean[0] + a[1][1] * mean[1] + a[1][2] * mean[2] + b[1]);
			center.z = (ufbx_real)(a[2][0] * mean[0] + a[2][1] * mean[1] + a[2][2] * mean[2] + b[2]);
			moments[v].center = center;

			// World covariance = A * Cov_local * A^T.
			for (size_t i = 0; i < 3; i++) {
				for (size_t j = 0; j <= i; j++) {
					double value = 0.0;
					for (size_t p = 0; p < 3; p++) {
						for (size_t q = 0; q < 3; q++) {
							value += a[i][p] * cov[p][q] * a[j][q];
						}
					}
					// Clear tiny negative diagonal noise; variances are
					// non-negative by construction.
					if (i == j && value < 0.0 && value > -1e-12) value = 0.0;
					moments[v].covariance[i][j] = (ufbx_real)value;
					moments[v].covariance[j][i] = (ufbx_real)value;
				}
			}
		}
	}

	for (size_t i = 0; i < UFBXI_CACHE_SHUTTER_SLOTS; i++) free(slots[i].vertices);
	free(accum);
	return ok ? vertex_count : 0;
}
