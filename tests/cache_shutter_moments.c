// Regression tests for `ufbx_cache_shutter_moments_vec3()`.
//
// Case groups:
//   normal:        core math on the bundled MCX cache (mean, covariance,
//                  affine transform mixing, transmission-knot-in-frame-gap).
//   boundary:      shutter spanning before/after all frames, zero transmission
//                  segments, single-frame channels, output size checks.
//   compatibility: in-memory MCX cache served through a custom open-file
//                  callback, mirror/scale from frame metadata, retry after a
//                  short read, and preserved outputs on error.

#include "ufbx.h"
#include "task_review/check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Deterministic in-memory MCX construction
// ---------------------------------------------------------------------------
//
// MCX is a Maya cache file: a sequence of MC records. In `FOR8` mode each
// record is `tag(4) | flags(4) | size(8) | payload padded to 8 bytes`. The
// tags `CACH`/`MYCH` are bare tags without a size. We build a cache with a
// single position channel whose frames lie on a non-uniform grid.

typedef struct {
	unsigned char *data;
	size_t size;
	size_t capacity;
} test_buffer;

static void buf_append(test_buffer *buf, const void *data, size_t size)
{
	if (buf->size + size > buf->capacity) {
		size_t capacity = buf->capacity ? buf->capacity * 2 : 256;
		while (capacity < buf->size + size) capacity *= 2;
		buf->data = (unsigned char *)realloc(buf->data, capacity);
		buf->capacity = capacity;
	}
	if (data) memcpy(buf->data + buf->size, data, size);
	else memset(buf->data + buf->size, 0, size);
	buf->size += size;
}

static void put_be32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

static void buf_u32(test_buffer *buf, uint32_t v)
{
	unsigned char d[4];
	put_be32(d, v);
	buf_append(buf, d, 4);
}

static void buf_u64(test_buffer *buf, uint64_t v)
{
	unsigned char d[8];
	put_be32(d, (uint32_t)(v >> 32));
	put_be32(d + 4, (uint32_t)v);
	buf_append(buf, d, 8);
}

static void buf_bare_tag(test_buffer *buf, const char *tag)
{
	buf_append(buf, tag, 4);
}

static void buf_begin_record(test_buffer *buf, const char *tag, size_t payload)
{
	buf_append(buf, tag, 4);
	buf_u32(buf, 0x00ff0000u); // flags word consumed in FOR8 mode
	buf_u64(buf, payload);
}

// Each MC record's payload is padded to a multiple of 8 bytes (the padding
// follows the payload within the record), independent of the absolute file
// offset.
static void buf_pad_payload(test_buffer *buf, size_t payload)
{
	size_t aligned = (payload + 7) & ~(size_t)7;
	unsigned char zero = 0;
	for (size_t i = payload; i < aligned; i++) buf_append(buf, &zero, 1);
}

// Append a framed record (tag/flags/size/payload padded to 8).
static void buf_record(test_buffer *buf, const char *tag, const void *payload, size_t size)
{
	buf_begin_record(buf, tag, size);
	if (size) buf_append(buf, payload, size);
	buf_pad_payload(buf, size);
}

// Append a framed 32-bit value record. In FOR8 mode the loader reads each
// scalar value as an 8-byte slot, so pad the value with four zero bytes.
static void buf_u32_record(test_buffer *buf, const char *tag, uint32_t value)
{
	unsigned char payload[4];
	put_be32(payload, value);
	buf_record(buf, tag, payload, sizeof(payload));
}

// Big-endian float payload for `num_vertices` positions.
static void buf_vec3_frame(test_buffer *buf, size_t num_vertices, const double *positions)
{
	size_t bytes = num_vertices * 12;
	buf_begin_record(buf, "FVCA", bytes);
	for (size_t i = 0; i < num_vertices; i++) {
		for (size_t axis = 0; axis < 3; axis++) {
			float value = (float)positions[i * 3 + axis];
			unsigned char d[4];
			memcpy(d, &value, 4);
			unsigned char raw[4] = { d[3], d[2], d[1], d[0] };
			buf_append(buf, raw, 4);
		}
	}
	buf_pad_payload(buf, bytes);
}

// Build a complete single-channel MCX file.
//   times      frame times in cache ticks (divided by 6000)
//   positions  num_frames * num_vertices * 3 values in "cache" space
static void build_mcx(test_buffer *buf, size_t num_frames, const uint32_t *ticks,
	size_t num_vertices, const double *positions)
{
	buf->size = 0;
	buf_bare_tag(buf, "FOR8");
	buf_u32(buf, 0x00000000u);
	buf_u64(buf, 0); // placeholder, patched below
	size_t size_offset = buf->size - 8;

	buf_bare_tag(buf, "CACH");

	unsigned char version[4] = { 0x30, 0x2e, 0x31, 0x00 };
	buf_record(buf, "VRSN", version, 4);

	buf_u32_record(buf, "STIM", 0);
	uint32_t last_tick = num_frames ? ticks[num_frames - 1] : 0;
	buf_u32_record(buf, "ETIM", last_tick);

	for (size_t f = 0; f < num_frames; f++) {
		buf_bare_tag(buf, "MYCH");
		buf_u32_record(buf, "TIME", ticks[f]);
		// Channel names must end with a NUL and are read padded to 8 bytes.
		char name[16];
		memset(name, 0, sizeof(name));
		memcpy(name, "positions", 9);
		buf_record(buf, "CHNM", name, 10);
		buf_u32_record(buf, "SIZE", (uint32_t)num_vertices);
		buf_vec3_frame(buf, num_vertices, positions + f * num_vertices * 3);
	}

	unsigned char terminator[8] = { 0 };
	buf_append(buf, terminator, 8);
	(void)ticks;

	// Patch the FOR8 payload size (bytes after the size field).
	put_be32(buf->data + size_offset, (uint32_t)((buf->size - (size_offset + 8)) >> 32));
	put_be32(buf->data + size_offset + 4, (uint32_t)(buf->size - (size_offset + 8)));
}

// ---------------------------------------------------------------------------
// Memory open-file callback
// ---------------------------------------------------------------------------

typedef struct {
	const unsigned char *data;
	size_t size;
	size_t position;
	size_t short_reads;
	size_t opens;
	bool fail_next_open;
} test_memory_stream;

static size_t test_memory_read(void *user, void *data, size_t size)
{
	test_memory_stream *stream = (test_memory_stream *)user;
	size_t remaining = stream->size - stream->position;
	size_t to_read = size < remaining ? size : remaining;
	if (stream->short_reads > 0 && to_read > 0) {
		stream->short_reads--;
		to_read = to_read > 1 ? to_read - 1 : 0;
	}
	memcpy(data, stream->data + stream->position, to_read);
	stream->position += to_read;
	return to_read;
}

static bool test_memory_skip(void *user, size_t size)
{
	test_memory_stream *stream = (test_memory_stream *)user;
	if (stream->position + size > stream->size) return false;
	stream->position += size;
	return true;
}

static uint64_t test_memory_size(void *user)
{
	test_memory_stream *stream = (test_memory_stream *)user;
	return (uint64_t)stream->size;
}

static void test_memory_close(void *user)
{
	(void)user;
}

// Opens the stream only for cache file paths; the XML is read from disk.
static bool test_open_file(void *user, ufbx_stream *stream, const char *path,
	size_t path_len, const ufbx_open_file_info *info)
{
	test_memory_stream *memory = (test_memory_stream *)user;
	(void)info;
	if (path_len >= 4 && memcmp(path + path_len - 4, ".xml", 4) == 0) {
		return ufbx_default_open_file(NULL, stream, path, path_len, info);
	}
	memory->opens++;
	memory->position = 0;
	if (memory->fail_next_open) {
		memory->fail_next_open = false;
		return false;
	}
	stream->read_fn = test_memory_read;
	stream->skip_fn = test_memory_skip;
	stream->size_fn = test_memory_size;
	stream->close_fn = test_memory_close;
	stream->user = memory;
	return true;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Dense reference: numerically integrate position and outer product over the
// shutter using the same linear interpolation rules as the production code.
typedef struct {
	ufbx_vec3 *frames;   // num_frames * num_vertices cache-space positions
	size_t num_frames;
	size_t num_vertices;
	double *frame_times;
	ufbx_matrix local_to_world;
} test_reference;

static ufbx_vec3 test_interp_position(const test_reference *ref, size_t vertex, double time)
{
	if (time <= ref->frame_times[0]) {
		return ref->frames[vertex];
	}
	size_t last = ref->num_frames - 1;
	if (time >= ref->frame_times[last]) {
		return ref->frames[last * ref->num_vertices + vertex];
	}
	size_t lo = 0, hi = last;
	while (hi - lo >= 2) {
		size_t mid = lo + (hi - lo) / 2;
		if (ref->frame_times[mid] <= time) lo = mid;
		else hi = mid;
	}
	double span = ref->frame_times[lo + 1] - ref->frame_times[lo];
	double rel = (time - ref->frame_times[lo]) / span;
	ufbx_vec3 a = ref->frames[lo * ref->num_vertices + vertex];
	ufbx_vec3 b = ref->frames[(lo + 1) * ref->num_vertices + vertex];
	ufbx_vec3 r;
	r.x = (ufbx_real)(a.x + (b.x - a.x) * rel);
	r.y = (ufbx_real)(a.y + (b.y - a.y) * rel);
	r.z = (ufbx_real)(a.z + (b.z - a.z) * rel);
	return r;
}

static double test_transmission(const ufbx_cache_shutter_curve *curve, double time)
{
	for (size_t i = 0; i + 1 < curve->num_control_points; i++) {
		if (time >= curve->times[i] && time <= curve->times[i + 1]) {
			double span = curve->times[i + 1] - curve->times[i];
			double rel = span > 0.0 ? (time - curve->times[i]) / span : 0.0;
			return (double)curve->transmission[i]
				+ ((double)curve->transmission[i + 1] - (double)curve->transmission[i]) * rel;
		}
	}
	return 0.0;
}

// Numerically integrate moments for one vertex; writes center and covariance.
static void test_reference_moment(const test_reference *ref,
	const ufbx_cache_shutter_curve *curve, size_t vertex,
	ufbx_vec3 *center, double covariance[3][3])
{
	double t0 = curve->times[0];
	double t1 = curve->times[curve->num_control_points - 1];
	// Integrate piecewise between all control points at high resolution.
	double total = 0.0;
	double sum_p[3] = { 0 };
	double sum_pp[3][3] = { { 0 } };
	for (size_t seg = 0; seg + 1 < curve->num_control_points; seg++) {
		size_t steps = 512;
		double a = curve->times[seg], b = curve->times[seg + 1];
		double dt = (b - a) / (double)steps;
		for (size_t s = 0; s < steps; s++) {
			double time = a + ((double)s + 0.5) * dt;
			double weight = test_transmission(curve, time);
			ufbx_vec3 local = test_interp_position(ref, vertex, time);
			ufbx_vec3 world = ufbx_transform_position(&ref->local_to_world, local);
			total += weight * dt;
			sum_p[0] += weight * dt * world.x;
			sum_p[1] += weight * dt * world.y;
			sum_p[2] += weight * dt * world.z;
			for (size_t i = 0; i < 3; i++) {
				for (size_t j = 0; j < 3; j++) {
					sum_pp[i][j] += weight * dt * world.v[i] * world.v[j];
				}
			}
		}
	}
	(void)t0; (void)t1;
	for (size_t i = 0; i < 3; i++) {
		center->v[i] = (ufbx_real)(sum_p[i] / total);
	}
	for (size_t i = 0; i < 3; i++) {
		for (size_t j = 0; j < 3; j++) {
			covariance[i][j] = sum_pp[i][j] / total - (double)center->v[i] * (double)center->v[j];
		}
	}
}

static double test_symmetric_delta(const ufbx_cache_shutter_moment *moment)
{
	double delta = 0.0;
	for (size_t i = 0; i < 3; i++) {
		for (size_t j = 0; j < 3; j++) {
			double d = fabs((double)moment->covariance[i][j] - (double)moment->covariance[j][i]);
			if (d > delta) delta = d;
		}
	}
	return delta;
}

// ---------------------------------------------------------------------------
// Shared fixture: bundled MCX cache
// ---------------------------------------------------------------------------

typedef struct {
	ufbx_geometry_cache *cache;
	ufbx_cache_channel *channel;
	size_t num_frames;
	size_t num_vertices;
	ufbx_vec3 *frames;
	double *frame_times;
	char path[512];
} test_bundled;

static int test_load_bundled(test_bundled *out)
{
	memset(out, 0, sizeof(*out));
	const char *root = getenv("TASK_REVIEW_ROOT");
	if (!root || !root[0]) root = ".";
	snprintf(out->path, sizeof(out->path), "%s/data/caches/sine_mxsf_regular/cache.xml", root);

	ufbx_error error;
	out->cache = ufbx_load_geometry_cache(out->path, NULL, &error);
	if (!out->cache) return 0;
	if (out->cache->channels.count == 0) return 0;

	out->channel = &out->cache->channels.data[0];
	out->num_frames = out->channel->frames.count;
	if (out->num_frames == 0) return 0;
	out->num_vertices = (size_t)out->channel->frames.data[0].data_count;
	if (out->num_vertices == 0) return 0;

	out->frames = (ufbx_vec3 *)malloc(sizeof(ufbx_vec3) * out->num_frames * out->num_vertices);
	out->frame_times = (double *)malloc(sizeof(double) * out->num_frames);
	if (!out->frames || !out->frame_times) return 0;

	for (size_t f = 0; f < out->num_frames; f++) {
		ufbx_cache_frame *frame = &out->channel->frames.data[f];
		out->frame_times[f] = frame->time;
		size_t read = ufbx_read_geometry_cache_vec3(frame, out->frames + f * out->num_vertices,
			out->num_vertices, NULL);
		if (read != out->num_vertices) return 0;
	}
	return 1;
}

static void test_free_bundled(test_bundled *bundled)
{
	ufbx_free_geometry_cache(bundled->cache);
	free(bundled->frames);
	free(bundled->frame_times);
	memset(bundled, 0, sizeof(*bundled));
}

// ---------------------------------------------------------------------------
// Case: normal
// ---------------------------------------------------------------------------

// The sine cache's first vertex oscillates in X and returns exactly to its
// starting position at the final frame. A shutter ending just before the last
// frame therefore must see it return to its start, which a two-point (only
// endpoints) reading would miss.
static int case_return_to_start(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	// Shutter from a mid-range time to just before the final frame.
	double t0 = bundled.frame_times[10];
	double t1 = bundled.frame_times[bundled.num_frames - 1] - 1e-4;
	double times[2] = { t0, t1 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);
	ufbx_cache_shutter_moment moment = moments[0];

	// Vertex 0 begins at x=-0.5 and ends at x=-0.5; its mean over a window
	// ending at the last frame should sit close to its starting X but also
	// reflect the arc in between. Compare against the dense reference.
	ufbx_vec3 ref_center;
	double ref_cov[3][3];
	test_reference reference;
	reference.frames = bundled.frames;
	reference.num_frames = bundled.num_frames;
	reference.num_vertices = bundled.num_vertices;
	reference.frame_times = bundled.frame_times;
	reference.local_to_world = identity;
	test_reference_moment(&reference, &curve, 0, &ref_center, ref_cov);

	// Position center matches the dense integral.
	TASK_CHECK(fabs((double)moment.center.x - (double)ref_center.x) < 2e-5);
	TASK_CHECK(fabs((double)moment.center.y - (double)ref_center.y) < 2e-5);
	TASK_CHECK(fabs((double)moment.center.z - (double)ref_center.z) < 2e-5);

	// The motion covariance in X is strictly positive (the vertex moves) even
	// though it starts and ends at the same point.
	TASK_CHECK((double)moment.covariance[0][0] > 1e-3);
	TASK_CHECK(fabs((double)moment.covariance[1][1]) < 1e-9);
	TASK_CHECK(fabs((double)moment.covariance[2][2]) < 1e-9);
	TASK_CHECK(test_symmetric_delta(&moment) < 1e-12);

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// A transmission knot falling exactly between two cache frames must split the
// integral at that knot. Compare a control point in a frame gap against the
// dense reference, and check that the result is independent of the piece split.
static int case_transmission_knot_between_frames(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	// Pick a shutter whose middle control point lies halfway between two
	// adjacent cache frames and whose transmission is non-linear across it.
	size_t gap = 6; // frame 6 -> 7
	double gap_mid = (bundled.frame_times[gap] + bundled.frame_times[gap + 1]) * 0.5;
	double times[3] = { bundled.frame_times[3], gap_mid, bundled.frame_times[12] };
	ufbx_real transmission[3] = { 0.1f, 0.9f, 0.2f };
	ufbx_cache_shutter_curve curve = { times, transmission, 3 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);

	test_reference reference;
	reference.frames = bundled.frames;
	reference.num_frames = bundled.num_frames;
	reference.num_vertices = bundled.num_vertices;
	reference.frame_times = bundled.frame_times;
	reference.local_to_world = identity;

	for (size_t v = 0; v < 4; v++) {
		ufbx_vec3 center;
		double cov[3][3];
		test_reference_moment(&reference, &curve, v, &center, cov);
		TASK_CHECK(fabs((double)moments[v].center.x - (double)center.x) < 2e-5);
		TASK_CHECK(fabs((double)moments[v].center.y - (double)center.y) < 2e-5);
		TASK_CHECK(fabs((double)moments[v].center.z - (double)center.z) < 2e-5);
		for (size_t i = 0; i < 3; i++) {
			for (size_t j = 0; j < 3; j++) {
				TASK_CHECK(fabs((double)moments[v].covariance[i][j] - cov[i][j]) < 5e-5);
			}
		}
		TASK_CHECK(test_symmetric_delta(&moments[v]) < 1e-12);
	}

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// A fixed world transform that shears X motion into Y must produce a non-zero
// XY covariance while leaving the center consistent with transformed mean.
static int case_transform_rotates_motion(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	// Vertex 0 moves only in X. Shear world.y = y + 2*x turns that motion into
	// Y as well, so the world covariance gains an XY cross term.
	ufbx_matrix shear = ufbx_identity_matrix;
	shear.m10 = 2.0f;
	shear.m03 = 0.25f;
	shear.m13 = -0.5f;
	shear.m23 = 1.0f;

	double times[2] = { bundled.frame_times[2], bundled.frame_times[20] };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *local = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	ufbx_cache_shutter_moment *world = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(local && world);
	ufbx_matrix identity = ufbx_identity_matrix;

	// Local moments (identity transform) for comparison.
	size_t num_local = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity,
		&curve, local, bundled.num_vertices, &opts);
	TASK_CHECK(num_local == bundled.num_vertices);

	size_t num_world = ufbx_cache_shutter_moments_vec3(bundled.channel, &shear,
		&curve, world, bundled.num_vertices, &opts);
	TASK_CHECK(num_world == bundled.num_vertices);
	ufbx_cache_shutter_moment local_moment = local[0];
	ufbx_cache_shutter_moment world_moment = world[0];

	// World center must equal the affine image of the local center.
	ufbx_vec3 expected = ufbx_transform_position(&shear, local_moment.center);
	TASK_CHECK(fabs((double)world_moment.center.x - (double)expected.x) < 1e-6);
	TASK_CHECK(fabs((double)world_moment.center.y - (double)expected.y) < 1e-6);
	TASK_CHECK(fabs((double)world_moment.center.z - (double)expected.z) < 1e-6);

	// X motion becomes an XY cross term: cov_xy = 2 * cov_xx for this shear.
	double cov_xx = (double)local_moment.covariance[0][0];
	TASK_CHECK(cov_xx > 1e-3);
	TASK_CHECK(fabs((double)world_moment.covariance[0][1] - 2.0 * cov_xx) < 1e-4);
	TASK_CHECK(fabs((double)world_moment.covariance[1][1] - 4.0 * cov_xx) < 1e-4);
	TASK_CHECK((double)world_moment.covariance[2][2] < 1e-9);
	TASK_CHECK(test_symmetric_delta(&world_moment) < 1e-12);

	// World covariance must equal A * Cov_local * A^T for the exact matrix.
	double a[3][3] = { { 1, 0, 0 }, { 2, 1, 0 }, { 0, 0, 1 } };
	double cov[3][3];
	for (size_t i = 0; i < 3; i++) {
		for (size_t j = 0; j < 3; j++) {
			cov[i][j] = 0.0;
			for (size_t p = 0; p < 3; p++) {
				for (size_t q = 0; q < 3; q++) {
					cov[i][j] += a[i][p] * (double)local_moment.covariance[p][q] * a[j][q];
				}
			}
		}
	}
	for (size_t i = 0; i < 3; i++) {
		for (size_t j = 0; j < 3; j++) {
			TASK_CHECK(fabs((double)world_moment.covariance[i][j] - cov[i][j]) < 1e-10);
		}
	}

	free(local);
	free(world);
	test_free_bundled(&bundled);
	return 0;
}

// ---------------------------------------------------------------------------
// Case: boundary
// ---------------------------------------------------------------------------

// A shutter entirely before the first frame must clamp to the first frame: the
// covariance is zero and the center equals the transformed first-frame position.
static int case_shutter_before_first_frame(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	double first = bundled.frame_times[0];
	double times[2] = { first - 5.0, first - 0.5 };
	ufbx_real transmission[2] = { 0.3f, 0.7f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);

	for (size_t v = 0; v < 3; v++) {
		ufbx_vec3 expected = bundled.frames[v];
		TASK_CHECK(fabs((double)moments[v].center.x - (double)expected.x) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.y - (double)expected.y) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.z - (double)expected.z) < 1e-6);
		for (size_t i = 0; i < 3; i++) {
			for (size_t j = 0; j < 3; j++) {
				TASK_CHECK(fabs((double)moments[v].covariance[i][j]) < 1e-9);
			}
		}
	}

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// A shutter entirely after the last frame must clamp to the last frame.
static int case_shutter_after_last_frame(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	size_t last = bundled.num_frames - 1;
	double times[3] = { bundled.frame_times[last] + 0.5,
		bundled.frame_times[last] + 1.0, bundled.frame_times[last] + 3.0 };
	ufbx_real transmission[3] = { 1.0f, 0.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 3 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);

	for (size_t v = 0; v < 2; v++) {
		ufbx_vec3 expected = bundled.frames[last * bundled.num_vertices + v];
		TASK_CHECK(fabs((double)moments[v].center.x - (double)expected.x) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.y - (double)expected.y) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.z - (double)expected.z) < 1e-6);
		for (size_t i = 0; i < 3; i++) {
			for (size_t j = 0; j < 3; j++) {
				TASK_CHECK(fabs((double)moments[v].covariance[i][j]) < 1e-9);
			}
		}
	}

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// A shutter spanning entirely across the cache must integrate the full motion,
// including the clamped tails, and match the dense reference.
static int case_shutter_spans_cache(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	double first = bundled.frame_times[0];
	double last = bundled.frame_times[bundled.num_frames - 1];
	double times[4] = { first - 0.2, first + (last - first) * 0.25,
		last - (last - first) * 0.1, last + 0.2 };
	ufbx_real transmission[4] = { 0.5f, 1.0f, 0.6f, 0.4f };
	ufbx_cache_shutter_curve curve = { times, transmission, 4 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);

	test_reference reference;
	reference.frames = bundled.frames;
	reference.num_frames = bundled.num_frames;
	reference.num_vertices = bundled.num_vertices;
	reference.frame_times = bundled.frame_times;
	reference.local_to_world = identity;

	for (size_t v = 0; v < 4; v++) {
		ufbx_vec3 center;
		double cov[3][3];
		// The dense reference sampling is uniform in time; the clamped tails
		// are captured because the reference clamps positions too.
		test_reference_moment(&reference, &curve, v, &center, cov);
		TASK_CHECK(fabs((double)moments[v].center.x - (double)center.x) < 3e-5);
		TASK_CHECK(fabs((double)moments[v].center.y - (double)center.y) < 3e-5);
		TASK_CHECK(fabs((double)moments[v].center.z - (double)center.z) < 3e-5);
	}

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// Output capacity must be honored: fewer slots than vertices fails without
// touching the output.
static int case_insufficient_output(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	double times[3] = { bundled.frame_times[2], bundled.frame_times[5], bundled.frame_times[8] };
	ufbx_real transmission[3] = { 1.0f, 0.5f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 3 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment sentinel;
	memset(&sentinel, 0x5a, sizeof(sentinel));
	ufbx_cache_shutter_moment out = sentinel;

	size_t num = ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		&out, 1, &opts);
	TASK_CHECK(num == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);

	test_free_bundled(&bundled);
	return 0;
}

// A zero-integral shutter curve (all transmissions zero) or a non-increasing
// time vector must be rejected.
static int case_invalid_shutter_curve(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment out;
	memset(&out, 0x5a, sizeof(out));
	ufbx_cache_shutter_moment sentinel = out;

	// Non-increasing times.
	double bad_times[3] = { bundled.frame_times[2], bundled.frame_times[1], bundled.frame_times[3] };
	ufbx_real transmission[3] = { 1.0f, 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { bad_times, transmission, 3 };
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &curve,
		&out, 1, &opts) == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);

	// Zero integral.
	double times[2] = { bundled.frame_times[2], bundled.frame_times[6] };
	ufbx_real zero[2] = { 0.0f, 0.0f };
	ufbx_cache_shutter_curve zero_curve = { times, zero, 2 };
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &zero_curve,
		&out, 1, &opts) == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);

	// Negative transmission.
	ufbx_real negative[2] = { 1.0f, -0.5f };
	ufbx_cache_shutter_curve negative_curve = { times, negative, 2 };
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(bundled.channel, &identity, &negative_curve,
		&out, 1, &opts) == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);

	test_free_bundled(&bundled);
	return 0;
}

// A single-frame channel behaves as a constant position.
static int case_single_frame_channel(void)
{
	test_bundled bundled;
	TASK_CHECK(test_load_bundled(&bundled));

	// Use a channel view with a single frame.
	ufbx_cache_channel single = *bundled.channel;
	single.frames.count = 1;

	double times[2] = { bundled.frame_times[0] - 1.0, bundled.frame_times[0] + 1.0 };
	ufbx_real transmission[2] = { 0.2f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment *moments = (ufbx_cache_shutter_moment *)malloc(
		sizeof(ufbx_cache_shutter_moment) * bundled.num_vertices);
	TASK_CHECK(moments);
	size_t num = ufbx_cache_shutter_moments_vec3(&single, &identity, &curve, moments, bundled.num_vertices, &opts);
	TASK_CHECK(num == bundled.num_vertices);

	for (size_t v = 0; v < 2; v++) {
		ufbx_vec3 expected = bundled.frames[v];
		TASK_CHECK(fabs((double)moments[v].center.x - (double)expected.x) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.y - (double)expected.y) < 1e-6);
		TASK_CHECK(fabs((double)moments[v].center.z - (double)expected.z) < 1e-6);
		TASK_CHECK((double)moments[v].covariance[0][0] < 1e-9);
	}

	free(moments);
	test_free_bundled(&bundled);
	return 0;
}

// ---------------------------------------------------------------------------
// Case: compatibility
// ---------------------------------------------------------------------------

// Vertex 0 of the memory cache returns to its start two frames before the end;
// its X motion spans a full out-and-back, so the covariance captures the fold
// back even though the endpoints agree.
static int case_short_cache_return(void)
{
	// Two frames with a third in the middle that returns to the first value,
	// at non-uniform times. Vertex 0: 0 -> 5 -> 0 over times 0, 0.25, 0.75.
	// Vertex 1: 0 -> 10 -> 20.
	const size_t num_frames = 3;
	const uint32_t ticks[3] = { 0, 1500, 4500 };
	const double positions[3 * 2 * 3] = {
		0.0, 0.0, 0.0,   0.0, 0.0, 0.0,
		5.0, 0.0, 0.0,  10.0, 0.0, 0.0,
		0.0, 0.0, 0.0,  20.0, 0.0, 0.0,
	};
	test_buffer buffer = { 0 };
	build_mcx(&buffer, num_frames, ticks, 2, positions);

	// Times are ticks / 6000: 0.0, 0.25, 0.75.
	test_memory_stream memory = { 0 };
	memory.data = buffer.data;
	memory.size = buffer.size;

	// The XML is read from disk; its sibling `.mcx` is served from memory by
	// the open-file callback below.
	const char *root = getenv("TASK_REVIEW_ROOT");
	if (!root || !root[0]) root = ".";
	char xml_path[512];
	snprintf(xml_path, sizeof(xml_path), "%s/data/caches/shutter_short_cache.xml", root);
	FILE *file = fopen(xml_path, "wb");
	TASK_CHECK(file);
	fputs("<?xml version=\"1.0\"?>\n"
		"<Autodesk_Cache_File>\n"
		"  <cacheType Type=\"OneFile\" Format=\"mcx\"/>\n"
		"  <cacheTimePerFrame TimePerFrame=\"250\"/>\n"
		"  <cacheVersion Version=\"2.0\"/>\n"
		"  <Channels>\n"
		"    <channel0 ChannelName=\"positions\" ChannelType=\"FloatVectorArray\" "
		"ChannelInterpretation=\"positions\" SamplingType=\"Regular\" SamplingRate=\"1000\" "
		"StartTime=\"0\" EndTime=\"4500\"/>\n"
		"  </Channels>\n"
		"</Autodesk_Cache_File>\n", file);
	fflush(file);
	fclose(file);

	ufbx_geometry_cache_opts cache_opts = { 0 };
	cache_opts.open_file_cb.fn = test_open_file;
	cache_opts.open_file_cb.user = &memory;
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(xml_path, &cache_opts, &error);
	TASK_CHECK(cache);
	TASK_CHECK(cache->channels.count == 1);

	ufbx_cache_channel *channel = &cache->channels.data[0];
	TASK_CHECK(channel->frames.count == num_frames);

	ufbx_cache_shutter_moments_opts opts = { 0 };
	opts.open_file_cb.fn = test_open_file;
	opts.open_file_cb.user = &memory;

	// Shutter spanning the whole cache with uniform transmission.
	double times[2] = { 0.0, 0.75 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moment moments[2];
	size_t num = ufbx_cache_shutter_moments_vec3(channel, &identity, &curve, moments, 2, &opts);
	TASK_CHECK(num == 2);

	// Vertex 0: piecewise linear 0 -> 5 over 0..0.25 then 5 -> 0 over 0.25..0.75.
	// Mean = (0.5*0.25*5/2? ) compute directly:
	//   segment 1: x(s)=5s, t in [0,0.25]; integral x = 0.25*2.5 = 0.625; weight .25
	//   segment 2: x(s)=5(1-s), t in [0.25,0.75]; integral x = 0.5*2.5 = 1.25; weight .5
	// mean = (0.625+1.25)/0.75 = 2.5
	TASK_CHECK(fabs((double)moments[0].center.x - 2.5) < 1e-6);
	TASK_CHECK(fabs((double)moments[0].center.y) < 1e-9);
	// Second moment: seg1 int x^2 = 0.25*(25/3)=2.08333; seg2 int x^2=0.5*(25/3)=4.16667
	// E[x^2] = 6.25/0.75 = 8.33333; var = 8.33333 - 6.25 = 2.08333
	TASK_CHECK(fabs((double)moments[0].covariance[0][0] - 25.0 / 12.0) < 1e-6);
	TASK_CHECK(fabs((double)moments[0].covariance[1][1]) < 1e-9);
	TASK_CHECK(test_symmetric_delta(&moments[0]) < 1e-12);

	// Vertex 1: piecewise linear 0 -> 10 -> 20; mean = (0.25*5 + 0.5*15)/0.75 = 11.6667
	TASK_CHECK(fabs((double)moments[1].center.x - (35.0 / 3.0)) < 1e-5);
	TASK_CHECK((double)moments[1].covariance[0][0] > 1e-3);

	// The evaluation must have read each source frame exactly once. Count the
	// opens: the XML load opens the mcx once to parse metadata, and the moment
	// evaluation opens it once per distinct frame used (three frames here).
	TASK_CHECK(memory.opens >= 3);
	TASK_CHECK(memory.opens <= 4);

	remove(xml_path);
	ufbx_free_geometry_cache(cache);
	free(buffer.data);
	return 0;
}

// Mirror and scale recorded in the frame metadata must be applied by the
// cache read path and reflected in the moments.
static int case_mirror_scale(void)
{
	const size_t num_frames = 2;
	const uint32_t ticks[2] = { 0, 6000 };
	const double positions[2 * 2 * 3] = {
		1.0, 2.0, 3.0,   -1.0, 4.0, 5.0,
		2.0, 2.0, 3.0,   -2.0, 4.0, 5.0,
	};
	test_buffer buffer = { 0 };
	build_mcx(&buffer, num_frames, ticks, 2, positions);

	test_memory_stream memory = { 0 };
	memory.data = buffer.data;
	memory.size = buffer.size;

	const char *root = getenv("TASK_REVIEW_ROOT");
	if (!root || !root[0]) root = ".";
	char xml_path[512];
	snprintf(xml_path, sizeof(xml_path), "%s/data/caches/shutter_mirror_scale.xml", root);
	FILE *file = fopen(xml_path, "wb");
	TASK_CHECK(file);
	fputs("<?xml version=\"1.0\"?>\n"
		"<Autodesk_Cache_File>\n"
		"  <cacheType Type=\"OneFile\" Format=\"mcx\"/>\n"
		"  <cacheTimePerFrame TimePerFrame=\"250\"/>\n"
		"  <cacheVersion Version=\"2.0\"/>\n"
		"  <Channels>\n"
		"    <channel0 ChannelName=\"positions\" ChannelType=\"FloatVectorArray\" "
		"ChannelInterpretation=\"positions\" SamplingType=\"Regular\" SamplingRate=\"1000\" "
		"StartTime=\"0\" EndTime=\"6000\"/>\n"
		"  </Channels>\n"
		"</Autodesk_Cache_File>\n", file);
	fflush(file);
	fclose(file);

	ufbx_geometry_cache_opts cache_opts = { 0 };
	cache_opts.open_file_cb.fn = test_open_file;
	cache_opts.open_file_cb.user = &memory;
	cache_opts.mirror_axis = UFBX_MIRROR_AXIS_X;
	cache_opts.use_scale_factor = true;
	cache_opts.scale_factor = 2.0f;
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(xml_path, &cache_opts, &error);
	TASK_CHECK(cache);

	ufbx_cache_channel *channel = &cache->channels.data[0];
	TASK_CHECK(channel->mirror_axis == UFBX_MIRROR_AXIS_X);
	TASK_CHECK((double)channel->scale_factor == 2.0);

	// Verify the raw frame read already mirrors X and scales everything.
	ufbx_vec3 frame0[2];
	{
		ufbx_geometry_cache_data_opts ro = { 0 };
		ro.open_file_cb.fn = test_open_file;
		ro.open_file_cb.user = &memory;
		TASK_CHECK(ufbx_read_geometry_cache_vec3(&channel->frames.data[0], frame0, 2, &ro) == 2);
	}
	TASK_CHECK(fabs((double)frame0[0].x - -2.0) < 1e-6); // 1.0 mirrored and scaled
	TASK_CHECK(fabs((double)frame0[0].y - 4.0) < 1e-6);
	// Frame 1: 2.0 -> mirrored -2.0 -> scaled -4.0
	ufbx_vec3 frame1[2];
	{
		ufbx_geometry_cache_data_opts ro = { 0 };
		ro.open_file_cb.fn = test_open_file;
		ro.open_file_cb.user = &memory;
		TASK_CHECK(ufbx_read_geometry_cache_vec3(&channel->frames.data[1], frame1, 2, &ro) == 2);
	}
	TASK_CHECK(fabs((double)frame1[0].x - -4.0) < 1e-6);

	double times[2] = { 0.0, 1.0 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	opts.open_file_cb.fn = test_open_file;
	opts.open_file_cb.user = &memory;
	ufbx_cache_shutter_moment moments[2];
	size_t num = ufbx_cache_shutter_moments_vec3(channel, &identity, &curve, moments, 2, &opts);
	TASK_CHECK(num == 2);

	// Vertex 0 X goes -2 -> -4; mean is -3, motion yields positive covariance.
	TASK_CHECK(fabs((double)moments[0].center.x - -3.0) < 1e-6);
	TASK_CHECK(fabs((double)moments[0].covariance[0][0] - 1.0 / 3.0) < 1e-6);
	// Vertex 1 X goes +2 -> +4 (sign flipped relative to vertex 0).
	TASK_CHECK(fabs((double)moments[1].center.x - 3.0) < 1e-6);

	remove(xml_path);
	ufbx_free_geometry_cache(cache);
	free(buffer.data);
	return 0;
}

// A short read from the middle frame must fail the evaluation without touching
// the output; a retry with a full stream then succeeds and matches the dense
// reference.
static int case_short_read_retry(void)
{
	const size_t num_frames = 4;
	const uint32_t ticks[4] = { 0, 1000, 3000, 6000 };
	const size_t num_vertices = 2;
	double positions[4 * 2 * 3];
	for (size_t f = 0; f < num_frames; f++) {
		for (size_t v = 0; v < num_vertices; v++) {
			positions[(f * num_vertices + v) * 3 + 0] = (double)f * 2.0 + (double)v;
			positions[(f * num_vertices + v) * 3 + 1] = (double)v * 3.0;
			positions[(f * num_vertices + v) * 3 + 2] = 1.0;
		}
	}
	test_buffer buffer = { 0 };
	build_mcx(&buffer, num_frames, ticks, num_vertices, positions);

	test_memory_stream memory = { 0 };
	memory.data = buffer.data;
	memory.size = buffer.size;

	const char *root = getenv("TASK_REVIEW_ROOT");
	if (!root || !root[0]) root = ".";
	char xml_path[512];
	snprintf(xml_path, sizeof(xml_path), "%s/data/caches/shutter_retry.xml", root);
	FILE *file = fopen(xml_path, "wb");
	TASK_CHECK(file);
	fputs("<?xml version=\"1.0\"?>\n"
		"<Autodesk_Cache_File>\n"
		"  <cacheType Type=\"OneFile\" Format=\"mcx\"/>\n"
		"  <cacheTimePerFrame TimePerFrame=\"250\"/>\n"
		"  <cacheVersion Version=\"2.0\"/>\n"
		"  <Channels>\n"
		"    <channel0 ChannelName=\"positions\" ChannelType=\"FloatVectorArray\" "
		"ChannelInterpretation=\"positions\" SamplingType=\"Regular\" SamplingRate=\"1000\" "
		"StartTime=\"0\" EndTime=\"6000\"/>\n"
		"  </Channels>\n"
		"</Autodesk_Cache_File>\n", file);
	fflush(file);
	fclose(file);

	ufbx_geometry_cache_opts cache_opts = { 0 };
	cache_opts.open_file_cb.fn = test_open_file;
	cache_opts.open_file_cb.user = &memory;
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(xml_path, &cache_opts, &error);
	TASK_CHECK(cache);
	TASK_CHECK(cache->channels.count == 1);

	ufbx_cache_channel *channel = &cache->channels.data[0];
	TASK_CHECK(channel->frames.count == num_frames);

	// Shutter spanning the whole cache; all frames are used.
	double times[2] = { 0.0, 1.0 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	opts.open_file_cb.fn = test_open_file;
	opts.open_file_cb.user = &memory;
	ufbx_cache_shutter_moment out[2];
	memset(out, 0x5a, sizeof(out));
	ufbx_cache_shutter_moment sentinel[2];
	memcpy(sentinel, out, sizeof(out));

	// First attempt: make the second frame read one byte short.
	memory.opens = 0;
	memory.short_reads = 1;
	memory.fail_next_open = false;
	size_t num = ufbx_cache_shutter_moments_vec3(channel, &identity, &curve, out, 2, &opts);
	TASK_CHECK(num == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);

	// The successful evaluation must load each one of the four frames exactly
	// once. Reset the open counter after metadata load so this counts only the
	// evaluation's own frame reads.
	memory.opens = 0;
	memory.short_reads = 0;
	num = ufbx_cache_shutter_moments_vec3(channel, &identity, &curve, out, 2, &opts);
	TASK_CHECK(num == 2);
	TASK_CHECK(memory.opens == num_frames);

	// Frame times: 0, 1/6, 0.5, 1. Vertex 0 X: 0, 2, 4, 6.
	// Compute expected mean piecewise: intervals [0,1/6],[1/6,0.5],[0.5,1].
	// x(t) rises linearly 0->2, then 2->4 (rate 2/(1/3)=6), then 4->6 (rate 2/0.5=4).
	double expected_mean = 0.0;
	double expected_second = 0.0;
	{
		struct { double a, b, xa, xb; } segs[3] = {
			{ 0.0, 1.0 / 6.0, 0.0, 2.0 },
			{ 1.0 / 6.0, 0.5, 2.0, 4.0 },
			{ 0.5, 1.0, 4.0, 6.0 },
		};
		for (size_t i = 0; i < 3; i++) {
			double a = segs[i].a, b = segs[i].b;
			double xa = segs[i].xa, xb = segs[i].xb;
			double dt = b - a;
			double slope = (xb - xa) / dt;
			// mean contribution
			double w1 = dt * (xa + 0.5 * slope * dt);
			// second moment contribution
			double w2 = dt * (xa * xa + xa * slope * dt + slope * slope * dt * dt / 3.0);
			expected_mean += w1;
			expected_second += w2;
		}
	}
	expected_mean /= 1.0;
	expected_second /= 1.0;
	TASK_CHECK(fabs((double)out[0].center.x - expected_mean) < 1e-6);
	TASK_CHECK(fabs((double)out[0].covariance[0][0] - (expected_second - expected_mean * expected_mean)) < 1e-6);
	TASK_CHECK(test_symmetric_delta(&out[0]) < 1e-12);

	remove(xml_path);
	ufbx_free_geometry_cache(cache);
	free(buffer.data);
	return 0;
}

// Missing cache file (open callback returns false) must leave the output
// untouched.
static int case_missing_frame_file(void)
{
	const size_t num_frames = 3;
	const uint32_t ticks[3] = { 0, 2500, 6000 };
	const double positions[3 * 1 * 3] = { 0, 0, 0, 1, 0, 0, 2, 0, 0 };
	test_buffer buffer = { 0 };
	build_mcx(&buffer, num_frames, ticks, 1, positions);

	test_memory_stream memory = { 0 };
	memory.data = buffer.data;
	memory.size = buffer.size;

	const char *root = getenv("TASK_REVIEW_ROOT");
	if (!root || !root[0]) root = ".";
	char xml_path[512];
	snprintf(xml_path, sizeof(xml_path), "%s/data/caches/shutter_missing.xml", root);
	FILE *file = fopen(xml_path, "wb");
	TASK_CHECK(file);
	fputs("<?xml version=\"1.0\"?>\n"
		"<Autodesk_Cache_File>\n"
		"  <cacheType Type=\"OneFile\" Format=\"mcx\"/>\n"
		"  <cacheTimePerFrame TimePerFrame=\"250\"/>\n"
		"  <cacheVersion Version=\"2.0\"/>\n"
		"  <Channels>\n"
		"    <channel0 ChannelName=\"positions\" ChannelType=\"FloatVectorArray\" "
		"ChannelInterpretation=\"positions\" SamplingType=\"Regular\" SamplingRate=\"1000\" "
		"StartTime=\"0\" EndTime=\"6000\"/>\n"
		"  </Channels>\n"
		"</Autodesk_Cache_File>\n", file);
	fflush(file);
	fclose(file);

	ufbx_geometry_cache_opts cache_opts = { 0 };
	cache_opts.open_file_cb.fn = test_open_file;
	cache_opts.open_file_cb.user = &memory;
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(xml_path, &cache_opts, &error);
	TASK_CHECK(cache);

	ufbx_cache_channel *channel = &cache->channels.data[0];
	double times[2] = { 0.0, 1.0 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };

	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	opts.open_file_cb.fn = test_open_file;
	opts.open_file_cb.user = &memory;

	ufbx_cache_shutter_moment out;
	memset(&out, 0x5a, sizeof(out));
	ufbx_cache_shutter_moment sentinel = out;

	// Refuse to open the frame file.
	memory.fail_next_open = true;
	size_t num = ufbx_cache_shutter_moments_vec3(channel, &identity, &curve, &out, 1, &opts);
	TASK_CHECK(num == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);

	remove(xml_path);
	ufbx_free_geometry_cache(cache);
	free(buffer.data);
	return 0;
}

// Inconsistent vertex counts across frames must be rejected without modifying
// the output.
static int case_mismatched_vertex_count(void)
{
	ufbx_cache_channel channel;
	memset(&channel, 0, sizeof(channel));
	channel.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_POSITION;

	ufbx_cache_frame frames[2];
	memset(frames, 0, sizeof(frames));
	for (size_t i = 0; i < 2; i++) {
		frames[i].time = (double)i;
		frames[i].data_format = UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT;
		frames[i].data_count = 3; // uniform count => passes the count check
	}
	channel.frames.data = frames;
	channel.frames.count = 2;

	double times[2] = { 0.0, 1.0 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };
	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moment out[3];
	memset(out, 0x5a, sizeof(out));
	ufbx_cache_shutter_moment sentinel[3];
	memcpy(sentinel, out, sizeof(out));

	// 3 vertices but only 2 output slots: rejected before any read.
	ufbx_cache_shutter_moments_opts opts = { 0 };
	size_t num = ufbx_cache_shutter_moments_vec3(&channel, &identity, &curve, out, 2, &opts);
	TASK_CHECK(num == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);

	// Now make one frame disagree while providing enough slots.
	frames[1].data_count = 4;
	num = ufbx_cache_shutter_moments_vec3(&channel, &identity, &curve, out, 3, &opts);
	TASK_CHECK(num == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);
	return 0;
}

// A non-position channel (eg. normals) is not accepted.
static int case_non_position_channel(void)
{
	ufbx_cache_channel channel;
	memset(&channel, 0, sizeof(channel));
	channel.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_NORMAL;

	ufbx_cache_frame frames[1];
	memset(frames, 0, sizeof(frames));
	frames[0].time = 0.0;
	frames[0].data_format = UFBX_CACHE_DATA_FORMAT_VEC3_FLOAT;
	frames[0].data_count = 1;
	channel.frames.data = frames;
	channel.frames.count = 1;

	double times[2] = { 0.0, 1.0 };
	ufbx_real transmission[2] = { 1.0f, 1.0f };
	ufbx_cache_shutter_curve curve = { times, transmission, 2 };
	ufbx_matrix identity = ufbx_identity_matrix;
	ufbx_cache_shutter_moments_opts opts = { 0 };
	ufbx_cache_shutter_moment out;
	memset(&out, 0x5a, sizeof(out));
	ufbx_cache_shutter_moment sentinel = out;

	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &identity, &curve,
		&out, 1, &opts) == 0);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof(out)) == 0);
	return 0;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
	// normal
	{ "normal", "return_to_start", case_return_to_start },
	{ "normal", "transmission_knot_between_frames", case_transmission_knot_between_frames },
	{ "normal", "transform_rotates_motion", case_transform_rotates_motion },
	// boundary
	{ "boundary", "before_first_frame", case_shutter_before_first_frame },
	{ "boundary", "after_last_frame", case_shutter_after_last_frame },
	{ "boundary", "spans_cache", case_shutter_spans_cache },
	{ "boundary", "insufficient_output", case_insufficient_output },
	{ "boundary", "invalid_shutter_curve", case_invalid_shutter_curve },
	{ "boundary", "single_frame_channel", case_single_frame_channel },
	// compatibility
	{ "compatibility", "short_cache_return", case_short_cache_return },
	{ "compatibility", "mirror_scale", case_mirror_scale },
	{ "compatibility", "short_read_retry", case_short_read_retry },
	{ "compatibility", "missing_frame_file", case_missing_frame_file },
	{ "compatibility", "mismatched_vertex_count", case_mismatched_vertex_count },
	{ "compatibility", "non_position_channel", case_non_position_channel },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
