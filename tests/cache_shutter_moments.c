// Regression tests for ufbx_cache_shutter_moments_vec3() (ufbx_cache_shutter.c).
//
// Cases are registered through `task_cases`/`task_case_count` and run by
// task_review/driver.c, assertions use TASK_CHECK from task_review/check.h.

#include "ufbx.h"
#include "task_review/check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// -- Shared helpers ---------------------------------------------------------

static ufbx_string test_str(const char *s)
{
	ufbx_string r;
	r.data = s;
	r.length = strlen(s);
	return r;
}

static ufbx_matrix test_identity(void)
{
	ufbx_matrix m;
	memset(&m, 0, sizeof(m));
	m.m00 = m.m11 = m.m22 = 1.0f;
	return m;
}

static double shutter_weight_at(const ufbx_cache_shutter_point *shutter, size_t count, double t)
{
	if (t <= shutter[0].time) return (double)shutter[0].weight;
	for (size_t i = 0; i + 1 < count; i++) {
		if (t < shutter[i + 1].time) {
			double r = (t - shutter[i].time) / (shutter[i + 1].time - shutter[i].time);
			return (double)shutter[i].weight + ((double)shutter[i + 1].weight - (double)shutter[i].weight) * r;
		}
	}
	return (double)shutter[count - 1].weight;
}

static void transform_point(const ufbx_matrix *m, const ufbx_vec3 *v, double *out)
{
	out[0] = (double)m->m00 * v->x + (double)m->m01 * v->y + (double)m->m02 * v->z + (double)m->m03;
	out[1] = (double)m->m10 * v->x + (double)m->m11 * v->y + (double)m->m12 * v->z + (double)m->m13;
	out[2] = (double)m->m20 * v->x + (double)m->m21 * v->y + (double)m->m22 * v->z + (double)m->m23;
}

// Independent reference: dense Simpson quadrature over the shutter interval,
// sampling positions through the regular ufbx_sample_geometry_cache_vec3() API.
static void reference_moments(const ufbx_cache_channel *channel, const ufbx_matrix *mat,
	const ufbx_cache_shutter_point *shutter, size_t num_shutter,
	ufbx_cache_shutter_moments *out, size_t n,
	const ufbx_geometry_cache_data_opts *opts, int steps)
{
	double t0 = shutter[0].time;
	double t1 = shutter[num_shutter - 1].time;
	double h = (t1 - t0) / (double)steps;
	ufbx_vec3 *tmp = (ufbx_vec3 *)malloc(n * sizeof(ufbx_vec3));
	double *m1 = (double *)calloc(n * 3, sizeof(double));
	double *m2 = (double *)calloc(n * 6, sizeof(double));
	double weight_sum = 0.0;
	for (int i = 0; i <= steps; i++) {
		double t = t0 + h * (double)i;
		double coef = (i == 0 || i == steps) ? 1.0 : (i & 1) ? 4.0 : 2.0;
		double w = coef * shutter_weight_at(shutter, num_shutter, t);
		size_t got = ufbx_sample_geometry_cache_vec3(channel, t, tmp, n, opts);
		if (got != n) {
			free(tmp); free(m1); free(m2);
			memset(out, 0, n * sizeof(*out));
			return;
		}
		weight_sum += w;
		for (size_t v = 0; v < n; v++) {
			double p[3];
			transform_point(mat, &tmp[v], p);
			m1[v * 3 + 0] += w * p[0];
			m1[v * 3 + 1] += w * p[1];
			m1[v * 3 + 2] += w * p[2];
			m2[v * 6 + 0] += w * p[0] * p[0];
			m2[v * 6 + 1] += w * p[0] * p[1];
			m2[v * 6 + 2] += w * p[0] * p[2];
			m2[v * 6 + 3] += w * p[1] * p[1];
			m2[v * 6 + 4] += w * p[1] * p[2];
			m2[v * 6 + 5] += w * p[2] * p[2];
		}
	}
	double inv_w = 1.0 / weight_sum;
	for (size_t v = 0; v < n; v++) {
		double cx = m1[v * 3 + 0] * inv_w;
		double cy = m1[v * 3 + 1] * inv_w;
		double cz = m1[v * 3 + 2] * inv_w;
		ufbx_cache_shutter_moments *o = &out[v];
		o->center.x = (ufbx_real)cx;
		o->center.y = (ufbx_real)cy;
		o->center.z = (ufbx_real)cz;
		o->covariance[0] = (ufbx_real)(m2[v * 6 + 0] * inv_w - cx * cx);
		o->covariance[1] = (ufbx_real)(m2[v * 6 + 1] * inv_w - cx * cy);
		o->covariance[2] = (ufbx_real)(m2[v * 6 + 2] * inv_w - cx * cz);
		o->covariance[3] = o->covariance[1];
		o->covariance[4] = (ufbx_real)(m2[v * 6 + 3] * inv_w - cy * cy);
		o->covariance[5] = (ufbx_real)(m2[v * 6 + 4] * inv_w - cy * cz);
		o->covariance[6] = o->covariance[2];
		o->covariance[7] = o->covariance[5];
		o->covariance[8] = (ufbx_real)(m2[v * 6 + 5] * inv_w - cz * cz);
	}
	free(tmp);
	free(m1);
	free(m2);
}

static int moments_close(const ufbx_cache_shutter_moments *a, const ufbx_cache_shutter_moments *b, double tol)
{
	if (fabs((double)a->center.x - (double)b->center.x) > tol) return 0;
	if (fabs((double)a->center.y - (double)b->center.y) > tol) return 0;
	if (fabs((double)a->center.z - (double)b->center.z) > tol) return 0;
	for (int i = 0; i < 9; i++) {
		if (fabs((double)a->covariance[i] - (double)b->covariance[i]) > tol) return 0;
	}
	return 1;
}

// -- In-memory cache file ---------------------------------------------------

#define MEM_MAX_FRAMES 8

typedef struct {
	const void *data;
	size_t size;
	size_t frame_bytes;
	int fail_frame;  // < Frame index to sabotage, -1 disables injection
	int fail_count;  // < Remaining sabotaged opens
	unsigned open_count[MEM_MAX_FRAMES];
} mem_file;

typedef struct {
	mem_file *file;
	size_t pos;
	size_t limit;
	int counted;
} mem_stream;

static void mem_note_frame(mem_stream *s)
{
	if (s->counted) return;
	s->counted = 1;
	size_t fi = s->file->frame_bytes > 0 ? s->pos / s->file->frame_bytes : 0;
	if (fi < MEM_MAX_FRAMES) s->file->open_count[fi]++;
	if ((int)fi == s->file->fail_frame && s->file->fail_count > 0) {
		// Truncate the stream in the middle of the frame data.
		s->file->fail_count--;
		s->limit = s->pos + s->file->frame_bytes / 2;
	}
}

static size_t mem_read_fn(void *user, void *data, size_t size)
{
	mem_stream *s = (mem_stream *)user;
	mem_note_frame(s);
	if (s->pos >= s->limit) return 0;
	size_t avail = s->limit - s->pos;
	if (size > avail) size = avail;
	memcpy(data, (const char *)s->file->data + s->pos, size);
	s->pos += size;
	return size;
}

static bool mem_skip_fn(void *user, size_t size)
{
	mem_stream *s = (mem_stream *)user;
	if (size > s->limit - s->pos) return false;
	s->pos += size;
	mem_note_frame(s);
	return true;
}

static void mem_close_fn(void *user)
{
	free(user);
}

static bool mem_open_file(void *user, ufbx_stream *stream, const char *path, size_t path_len, const ufbx_open_file_info *info)
{
	(void)path; (void)path_len; (void)info;
	mem_file *file = (mem_file *)user;
	mem_stream *s = (mem_stream *)calloc(1, sizeof(mem_stream));
	if (!s) return false;
	s->file = file;
	s->limit = file->size;
	stream->read_fn = mem_read_fn;
	stream->skip_fn = mem_skip_fn;
	stream->close_fn = mem_close_fn;
	stream->user = s;
	return true;
}

// Build a single-channel position cache backed by `data` (frame-major
// `double[num_frames][num_verts][3]`, little endian).
static void build_mem_channel(ufbx_cache_channel *channel, ufbx_cache_frame *frames,
	size_t num_frames, size_t num_verts, const double *times)
{
	memset(frames, 0, num_frames * sizeof(*frames));
	for (size_t i = 0; i < num_frames; i++) {
		ufbx_cache_frame *f = &frames[i];
		f->channel = test_str("mem");
		f->time = times[i];
		f->filename = test_str("memory");
		f->file_format = UFBX_CACHE_FILE_FORMAT_MC;
		f->mirror_axis = UFBX_MIRROR_AXIS_NONE;
		f->scale_factor = 1.0f;
		f->data_format = UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE;
		f->data_encoding = UFBX_CACHE_DATA_ENCODING_LITTLE_ENDIAN;
		f->data_offset = (uint64_t)(i * num_verts * 3 * sizeof(double));
		f->data_count = (uint32_t)num_verts;
		f->data_element_bytes = (uint32_t)(3 * sizeof(double));
		f->data_total_bytes = (uint64_t)(num_verts * 3 * sizeof(double));
	}
	memset(channel, 0, sizeof(*channel));
	channel->name = test_str("mem");
	channel->interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_POSITION;
	channel->frames.data = frames;
	channel->frames.count = num_frames;
}

// Fold-back cache: vertex 0 leaves and returns to its start before the last
// frame, vertex 1 is static.
#define FOLD_FRAMES 4
#define FOLD_VERTS 2
static double fold_data[FOLD_FRAMES][FOLD_VERTS][3] = {
	{ { 0.0, 0.0, 0.0 }, { 1.0, 2.0, 3.0 } },
	{ { 2.0, 0.0, 0.0 }, { 1.0, 2.0, 3.0 } },
	{ { 0.0, 0.0, 0.0 }, { 1.0, 2.0, 3.0 } },
	{ { 0.0, 0.0, 0.0 }, { 1.0, 2.0, 3.0 } },
};
static const double fold_times[FOLD_FRAMES] = { 0.0, 1.0, 2.0, 3.0 };

static void make_fold_channel(ufbx_cache_channel *channel, ufbx_cache_frame *frames, mem_file *file)
{
	build_mem_channel(channel, frames, FOLD_FRAMES, FOLD_VERTS, fold_times);
	memset(file, 0, sizeof(*file));
	file->data = fold_data;
	file->size = sizeof(fold_data);
	file->frame_bytes = FOLD_VERTS * 3 * sizeof(double);
	file->fail_frame = -1;
}

// -- normal -----------------------------------------------------------------

// Real MCX geometry cache: moments over a shutter spanning past the frame
// range, cross-checked against dense sampling of the regular sample API.
static int case_mcx_channel_moments(void)
{
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache("data/caches/sine_mxsf_regular/cache.xml", NULL, &error);
	TASK_CHECK(cache != NULL);

	const ufbx_cache_channel *channel = &cache->channels.data[0];
	TASK_CHECK(channel->interpretation == UFBX_CACHE_INTERPRETATION_VERTEX_POSITION);
	size_t n = channel->frames.data[0].data_count;
	TASK_CHECK(n == 36);
	TASK_CHECK(channel->frames.count == 30);

	// Scale, then rotate around Z, then translate.
	double ca = cos(0.7), sa = sin(0.7);
	ufbx_matrix mat;
	memset(&mat, 0, sizeof(mat));
	mat.m00 = (ufbx_real)(2.0 * ca); mat.m01 = (ufbx_real)(-sa);
	mat.m10 = (ufbx_real)(2.0 * sa); mat.m11 = (ufbx_real)ca;
	mat.m22 = 0.5f;
	mat.m03 = 1.0f; mat.m13 = -2.0f; mat.m23 = 0.5f;

	double t_first = channel->frames.data[0].time;
	double t_last = channel->frames.data[channel->frames.count - 1].time;
	ufbx_cache_shutter_point shutter[] = {
		{ t_first - 0.02, 0.4f },
		{ 0.3, 1.0f },
		{ 0.7, 0.5f },
		{ t_last + 0.03, 0.8f },
	};

	ufbx_cache_shutter_moments *got = (ufbx_cache_shutter_moments *)calloc(n + 2, sizeof(*got));
	ufbx_cache_shutter_moments *ref = (ufbx_cache_shutter_moments *)calloc(n, sizeof(*ref));
	TASK_CHECK(got != NULL && ref != NULL);
	got[n].center.x = 12345.0f; // sentinel past the vertex count

	size_t written = ufbx_cache_shutter_moments_vec3(channel, &mat, shutter, 4, got, n + 2, NULL);
	TASK_CHECK(written == n);
	TASK_CHECK(got[n].center.x == 12345.0f); // extra slots untouched

	reference_moments(channel, &mat, shutter, 4, ref, n, NULL, 12000);

	int all_close = 1;
	int symmetric = 1;
	int diag_ok = 1;
	int moved = 0;
	for (size_t v = 0; v < n; v++) {
		if (!moments_close(&got[v], &ref[v], 1e-6)) all_close = 0;
		if (got[v].covariance[1] != got[v].covariance[3]) symmetric = 0;
		if (got[v].covariance[2] != got[v].covariance[6]) symmetric = 0;
		if (got[v].covariance[5] != got[v].covariance[7]) symmetric = 0;
		if ((double)got[v].covariance[0] < -1e-9) diag_ok = 0;
		if ((double)got[v].covariance[4] < -1e-9) diag_ok = 0;
		if ((double)got[v].covariance[8] < -1e-9) diag_ok = 0;
		double trace = (double)got[v].covariance[0] + (double)got[v].covariance[4] + (double)got[v].covariance[8];
		if (trace > 1e-6) moved = 1;
	}
	TASK_CHECK(all_close);
	TASK_CHECK(symmetric);
	TASK_CHECK(diag_ok);
	TASK_CHECK(moved); // the cache actually deforms over the shutter

	free(got);
	free(ref);
	ufbx_free_geometry_cache(cache);
	return 0;
}

// Hand-built in-memory cache read through a memory open-file callback: a
// vertex folds back to its start point mid-shutter, checked against
// closed-form expectations.
static int case_memory_foldback_analytic(void)
{
	ufbx_cache_frame frames[FOLD_FRAMES];
	ufbx_cache_channel channel;
	mem_file file;
	make_fold_channel(&channel, frames, &file);

	ufbx_geometry_cache_data_opts opts;
	memset(&opts, 0, sizeof(opts));
	opts.open_file_cb.fn = mem_open_file;
	opts.open_file_cb.user = &file;

	ufbx_matrix identity = test_identity();
	ufbx_cache_shutter_point shutter[] = {
		{ 0.0, 1.0f },
		{ 3.0, 1.0f },
	};
	ufbx_cache_shutter_moments got[FOLD_VERTS];
	memset(got, 0, sizeof(got));

	size_t written = ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, got, FOLD_VERTS, &opts);
	TASK_CHECK(written == FOLD_VERTS);

	// x(t) = 2t on [0,1], 4-2t on [1,2], 0 on [2,3], uniform weight over [0,3]:
	// E[x] = 2/3, E[x^2] = 8/9, Var[x] = 4/9.
	double tol = 1e-9;
	TASK_CHECK(fabs((double)got[0].center.x - 2.0 / 3.0) < tol);
	TASK_CHECK(fabs((double)got[0].center.y) < tol);
	TASK_CHECK(fabs((double)got[0].center.z) < tol);
	TASK_CHECK(fabs((double)got[0].covariance[0] - 4.0 / 9.0) < tol);
	for (int i = 1; i < 9; i++) {
		TASK_CHECK(fabs((double)got[0].covariance[i]) < tol);
	}

	// Static vertex: exact center, zero covariance.
	TASK_CHECK(fabs((double)got[1].center.x - 1.0) < tol);
	TASK_CHECK(fabs((double)got[1].center.y - 2.0) < tol);
	TASK_CHECK(fabs((double)got[1].center.z - 3.0) < tol);
	for (int i = 0; i < 9; i++) {
		TASK_CHECK(fabs((double)got[1].covariance[i]) < tol);
	}

	// The fold-back must be visible: the center is pulled away from both the
	// start (0) and the naive endpoint-only guess, and the covariance is
	// clearly non-zero even though the vertex ends where it started.
	TASK_CHECK((double)got[0].center.x > 0.5);
	TASK_CHECK((double)got[0].covariance[0] > 0.4);
	return 0;
}

// -- boundary ---------------------------------------------------------------

// Shutter extends past both end frames (clamping), the transmittance kink
// falls exactly between two frames, and the world transform rotates the
// x-axis motion into an xy-correlated covariance.
static int case_kink_clamp_transform(void)
{
	ufbx_cache_frame frames[FOLD_FRAMES];
	ufbx_cache_channel channel;
	mem_file file;
	make_fold_channel(&channel, frames, &file);

	ufbx_geometry_cache_data_opts opts;
	memset(&opts, 0, sizeof(opts));
	opts.open_file_cb.fn = mem_open_file;
	opts.open_file_cb.user = &file;

	// 45 degree rotation around Z plus translation: local x motion becomes
	// equal parts world x and y.
	double s = sqrt(0.5);
	ufbx_matrix mat;
	memset(&mat, 0, sizeof(mat));
	mat.m00 = (ufbx_real)s; mat.m01 = (ufbx_real)(-s);
	mat.m10 = (ufbx_real)s; mat.m11 = (ufbx_real)s;
	mat.m22 = 1.0f;
	mat.m03 = 10.0f; mat.m13 = 20.0f; mat.m23 = 30.0f;

	// Kink at t=1.5 (between frames at 1 and 2), interval wider than [0,3].
	ufbx_cache_shutter_point shutter[] = {
		{ -1.0, 0.5f },
		{ 1.5, 1.0f },
		{ 4.0, 0.25f },
	};

	ufbx_cache_shutter_moments got[FOLD_VERTS], ref[FOLD_VERTS];
	memset(got, 0, sizeof(got));
	size_t written = ufbx_cache_shutter_moments_vec3(&channel, &mat, shutter, 3, got, FOLD_VERTS, &opts);
	TASK_CHECK(written == FOLD_VERTS);

	reference_moments(&channel, &mat, shutter, 3, ref, FOLD_VERTS, &opts, 5000);
	TASK_CHECK(moments_close(&got[0], &ref[0], 1e-9));
	TASK_CHECK(moments_close(&got[1], &ref[1], 1e-9));

	// The x-only local motion must show up as an xy correlation in world space.
	double cxx = (double)got[0].covariance[0];
	double cxy = (double)got[0].covariance[1];
	double cyy = (double)got[0].covariance[4];
	TASK_CHECK(cxx > 1e-3);
	TASK_CHECK(fabs(cxy - cxx) < 1e-9);
	TASK_CHECK(fabs(cyy - cxx) < 1e-9);
	TASK_CHECK(fabs((double)got[0].covariance[2]) < 1e-12);
	TASK_CHECK(fabs((double)got[0].covariance[5]) < 1e-12);
	TASK_CHECK(fabs((double)got[0].covariance[8]) < 1e-12);

	// Center is offset by the translation, equally in x and y.
	TASK_CHECK(fabs(((double)got[0].center.x - 10.0) - ((double)got[0].center.y - 20.0)) < 1e-9);
	TASK_CHECK(fabs((double)got[0].center.z - 30.0) < 1e-12);

	// Static vertex maps exactly through the transform with zero covariance.
	TASK_CHECK(fabs((double)got[1].center.x - (10.0 + s * 1.0 - s * 2.0)) < 1e-12);
	TASK_CHECK(fabs((double)got[1].center.y - (20.0 + s * 1.0 + s * 2.0)) < 1e-12);
	TASK_CHECK(fabs((double)got[1].center.z - 33.0) < 1e-12);
	for (int i = 0; i < 9; i++) {
		TASK_CHECK(fabs((double)got[1].covariance[i]) < 1e-12);
	}

	// Clamping must matter: the same shutter weights restricted to the frame
	// range give a different center for the moving vertex.
	ufbx_cache_shutter_point inner[] = {
		{ 0.0, 0.5f },
		{ 1.5, 1.0f },
		{ 3.0, 0.25f },
	};
	ufbx_cache_shutter_moments clamped[FOLD_VERTS];
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &mat, inner, 3, clamped, FOLD_VERTS, &opts) == FOLD_VERTS);
	TASK_CHECK(fabs((double)clamped[0].center.x - (double)got[0].center.x) > 1e-3);
	return 0;
}

// Invalid inputs must fail without touching the output slots.
static int case_invalid_inputs_preserve_output(void)
{
	ufbx_cache_frame frames[FOLD_FRAMES];
	ufbx_cache_channel channel;
	mem_file file;
	make_fold_channel(&channel, frames, &file);

	ufbx_geometry_cache_data_opts opts;
	memset(&opts, 0, sizeof(opts));
	opts.open_file_cb.fn = mem_open_file;
	opts.open_file_cb.user = &file;

	ufbx_matrix identity = test_identity();
	ufbx_cache_shutter_point shutter[] = {
		{ 0.0, 1.0f },
		{ 3.0, 1.0f },
	};

	ufbx_cache_shutter_moments out[FOLD_VERTS];
	int preserved = 1;
	size_t result = 999;

#define RESET_OUT() do { \
		for (int i = 0; i < FOLD_VERTS; i++) { \
			out[i].center.x = 12345.0f; out[i].center.y = 12346.0f; out[i].center.z = 12347.0f; \
			for (int j = 0; j < 9; j++) out[i].covariance[j] = 12348.0f; \
		} \
	} while (0)

#define CHECK_PRESERVED() do { \
		for (int i = 0; i < FOLD_VERTS; i++) { \
			if ((double)out[i].center.x != 12345.0) preserved = 0; \
			if ((double)out[i].center.y != 12346.0) preserved = 0; \
			if ((double)out[i].center.z != 12347.0) preserved = 0; \
			for (int j = 0; j < 9; j++) if ((double)out[i].covariance[j] != 12348.0) preserved = 0; \
		} \
	} while (0)

#define EXPECT_FAIL(expr) do { \
		RESET_OUT(); \
		result = (expr); \
		TASK_CHECK(result == 0); \
		CHECK_PRESERVED(); \
	} while (0)

	// Output slots too small.
	EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, out, FOLD_VERTS - 1, &opts));

	// Zero total transmittance weight.
	{
		ufbx_cache_shutter_point zero_w[] = { { 0.0, 0.0f }, { 3.0, 0.0f } };
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, zero_w, 2, out, FOLD_VERTS, &opts));
	}
	// Negative weight.
	{
		ufbx_cache_shutter_point neg_w[] = { { 0.0, 1.0f }, { 3.0, -0.5f } };
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, neg_w, 2, out, FOLD_VERTS, &opts));
	}
	// Non-increasing shutter times.
	{
		ufbx_cache_shutter_point flat_t[] = { { 1.0, 1.0f }, { 1.0, 1.0f } };
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, flat_t, 2, out, FOLD_VERTS, &opts));
	}
	// Non-finite shutter time.
	{
		ufbx_cache_shutter_point nan_t[] = { { 0.0, 1.0f }, { NAN, 1.0f } };
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, nan_t, 2, out, FOLD_VERTS, &opts));
	}
	// Single control point.
	EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 1, out, FOLD_VERTS, &opts));

	// Non-finite transform.
	{
		ufbx_matrix bad = identity;
		bad.m11 = (ufbx_real)NAN;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &bad, shutter, 2, out, FOLD_VERTS, &opts));
	}
	{
		ufbx_matrix bad = identity;
		bad.m03 = (ufbx_real)INFINITY;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &bad, shutter, 2, out, FOLD_VERTS, &opts));
	}

	// Inconsistent vertex counts between frames.
	{
		ufbx_cache_frame bad_frames[FOLD_FRAMES];
		ufbx_cache_channel bad_channel;
		make_fold_channel(&bad_channel, bad_frames, &file);
		bad_channel.frames.data[2].data_count = FOLD_VERTS - 1;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&bad_channel, &identity, shutter, 2, out, FOLD_VERTS, &opts));
	}
	// Missing frames.
	{
		ufbx_cache_channel empty_channel = channel;
		empty_channel.frames.count = 0;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&empty_channel, &identity, shutter, 2, out, FOLD_VERTS, &opts));
	}
	// Non-position channel.
	{
		ufbx_cache_channel normal_channel = channel;
		normal_channel.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_NORMAL;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&normal_channel, &identity, shutter, 2, out, FOLD_VERTS, &opts));
	}
	// Non-vec3 frame data.
	{
		ufbx_cache_frame bad_frames[FOLD_FRAMES];
		ufbx_cache_channel bad_channel;
		make_fold_channel(&bad_channel, bad_frames, &file);
		bad_channel.frames.data[1].data_format = UFBX_CACHE_DATA_FORMAT_REAL_DOUBLE;
		EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&bad_channel, &identity, shutter, 2, out, FOLD_VERTS, &opts));
	}
	// NULL arguments.
	EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(NULL, &identity, shutter, 2, out, FOLD_VERTS, &opts));
	EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, NULL, shutter, 2, out, FOLD_VERTS, &opts));
	EXPECT_FAIL(ufbx_cache_shutter_moments_vec3(&channel, &identity, NULL, 2, out, FOLD_VERTS, &opts));
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, NULL, FOLD_VERTS, &opts) == 0);

	TASK_CHECK(preserved);

	// The channel still evaluates fine after all the rejected calls.
	RESET_OUT();
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, out, FOLD_VERTS, &opts) == FOLD_VERTS);
	TASK_CHECK(fabs((double)out[0].center.x - 2.0 / 3.0) < 1e-9);

#undef EXPECT_FAIL
#undef CHECK_PRESERVED
#undef RESET_OUT
	return 0;
}

// -- compatibility ----------------------------------------------------------

// Zig-zag cache with an extra frame beyond the shutter interval.
#define ZIG_FRAMES 5
#define ZIG_VERTS 2
static double zig_data[ZIG_FRAMES][ZIG_VERTS][3] = {
	{ { 0.0, 0.0, 0.0 }, { 5.0, 5.0, 5.0 } },
	{ { 1.0, 0.0, 0.0 }, { 5.0, 5.0, 5.0 } },
	{ { 0.0, 0.0, 0.0 }, { 5.0, 5.0, 5.0 } },
	{ { 1.0, 0.0, 0.0 }, { 5.0, 5.0, 5.0 } },
	{ { 0.0, 0.0, 0.0 }, { 5.0, 5.0, 5.0 } },
};
static const double zig_times[ZIG_FRAMES] = { 0.0, 1.0, 2.0, 3.0, 4.0 };

// A short read on an intermediate frame fails cleanly and preserves outputs;
// retrying with intact data succeeds and reads each needed frame once.
static int case_short_read_retry(void)
{
	ufbx_cache_frame frames[ZIG_FRAMES];
	ufbx_cache_channel channel;
	build_mem_channel(&channel, frames, ZIG_FRAMES, ZIG_VERTS, zig_times);

	mem_file file;
	memset(&file, 0, sizeof(file));
	file.data = zig_data;
	file.size = sizeof(zig_data);
	file.frame_bytes = ZIG_VERTS * 3 * sizeof(double);
	file.fail_frame = 2; // intermediate frame inside the shutter
	file.fail_count = 1;

	ufbx_geometry_cache_data_opts opts;
	memset(&opts, 0, sizeof(opts));
	opts.open_file_cb.fn = mem_open_file;
	opts.open_file_cb.user = &file;

	ufbx_matrix identity = test_identity();
	ufbx_cache_shutter_point shutter[] = {
		{ 0.5, 1.0f },
		{ 2.5, 1.0f },
	};

	ufbx_cache_shutter_moments out[ZIG_VERTS];
	for (int i = 0; i < ZIG_VERTS; i++) {
		out[i].center.x = 777.0f;
		for (int j = 0; j < 9; j++) out[i].covariance[j] = 888.0f;
	}

	// First evaluation hits the truncated frame and must fail cleanly.
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, out, ZIG_VERTS, &opts) == 0);
	TASK_CHECK((double)out[0].center.x == 777.0);
	TASK_CHECK((double)out[1].center.x == 777.0);
	TASK_CHECK((double)out[0].covariance[0] == 888.0);
	TASK_CHECK((double)out[1].covariance[8] == 888.0);
	TASK_CHECK(file.open_count[2] == 1); // the bad frame was attempted once

	// Retry with intact data.
	memset(file.open_count, 0, sizeof(file.open_count));
	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&channel, &identity, shutter, 2, out, ZIG_VERTS, &opts) == ZIG_VERTS);

	// Each frame overlapping the shutter is read exactly once per evaluation,
	// the frame past the shutter end is never touched.
	TASK_CHECK(file.open_count[0] == 1);
	TASK_CHECK(file.open_count[1] == 1);
	TASK_CHECK(file.open_count[2] == 1);
	TASK_CHECK(file.open_count[3] == 1);
	TASK_CHECK(file.open_count[4] == 0);

	ufbx_cache_shutter_moments ref[ZIG_VERTS];
	reference_moments(&channel, &identity, shutter, 2, ref, ZIG_VERTS, &opts, 2000);
	TASK_CHECK(moments_close(&out[0], &ref[0], 1e-9));
	TASK_CHECK(moments_close(&out[1], &ref[1], 1e-9));

	// x(t) over [0.5,2.5] with uniform weight: 0.5..1 on [0.5,1], 1..0 on
	// [1,2], 0..0.5 on [2,2.5]: E[x] = (0.375 + 0.5 + 0.125)/2 = 0.5,
	// E[x^2] = (7/24 + 1/3 + 1/24)/2 = 1/3, Var[x] = 1/3 - 1/4 = 1/12.
	TASK_CHECK(fabs((double)out[0].center.x - 0.5) < 1e-9);
	TASK_CHECK(fabs((double)out[0].covariance[0] - 1.0 / 12.0) < 1e-9);
	TASK_CHECK(fabs((double)out[1].center.x - 5.0) < 1e-12);
	TASK_CHECK(fabs((double)out[1].covariance[0]) < 1e-12);
	return 0;
}

// The pre-existing sample interface keeps working on a hand-built preview
// channel with irregular frame times, and the shutter moments match dense
// sampling of that same interface.
static int case_preview_channel_sample_api(void)
{
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache("data/caches/sine_mxsf_regular/cache.xml", NULL, &error);
	TASK_CHECK(cache != NULL);

	const ufbx_cache_channel *source = &cache->channels.data[0];
	TASK_CHECK(source->frames.count >= 5);
	ufbx_cache_frame frames[] = {
		source->frames.data[0], source->frames.data[1], source->frames.data[4],
	};
	TASK_CHECK(frames[1].time > frames[0].time);
	TASK_CHECK(frames[2].time - frames[1].time > frames[1].time - frames[0].time);

	ufbx_cache_channel preview = *source;
	preview.frames.data = frames;
	preview.frames.count = 3;

	size_t n = frames[0].data_count;
	ufbx_vec3 *begin = (ufbx_vec3 *)malloc(n * sizeof(ufbx_vec3));
	ufbx_vec3 *end = (ufbx_vec3 *)malloc(n * sizeof(ufbx_vec3));
	ufbx_vec3 *mid = (ufbx_vec3 *)malloc(n * sizeof(ufbx_vec3));
	TASK_CHECK(begin != NULL && end != NULL && mid != NULL);

	// The original sample interface still interpolates by actual time.
	TASK_CHECK(ufbx_read_geometry_cache_vec3(&frames[1], begin, n, NULL) == n);
	TASK_CHECK(ufbx_read_geometry_cache_vec3(&frames[2], end, n, NULL) == n);
	double mid_time = (frames[1].time + frames[2].time) * 0.5;
	TASK_CHECK(ufbx_sample_geometry_cache_vec3(&preview, mid_time, mid, n, NULL) == n);
	double max_err = 0.0;
	for (size_t i = 0; i < n; i++) {
		max_err = fmax(max_err, fabs((double)mid[i].x - ((double)begin[i].x + (double)end[i].x) * 0.5));
		max_err = fmax(max_err, fabs((double)mid[i].y - ((double)begin[i].y + (double)end[i].y) * 0.5));
		max_err = fmax(max_err, fabs((double)mid[i].z - ((double)begin[i].z + (double)end[i].z) * 0.5));
	}
	TASK_CHECK(max_err < 1e-8);

	ufbx_matrix mat = test_identity();
	mat.m03 = 0.25f; mat.m13 = -0.5f;

	ufbx_cache_shutter_point shutter[] = {
		{ frames[0].time - 0.01, 1.0f },
		{ (frames[1].time + frames[2].time) * 0.5, 0.6f },
		{ frames[2].time + 0.02, 0.9f },
	};

	ufbx_cache_shutter_moments *got = (ufbx_cache_shutter_moments *)calloc(n, sizeof(*got));
	ufbx_cache_shutter_moments *ref = (ufbx_cache_shutter_moments *)calloc(n, sizeof(*ref));
	TASK_CHECK(got != NULL && ref != NULL);

	TASK_CHECK(ufbx_cache_shutter_moments_vec3(&preview, &mat, shutter, 3, got, n, NULL) == n);
	reference_moments(&preview, &mat, shutter, 3, ref, n, NULL, 8000);

	int all_close = 1;
	for (size_t v = 0; v < n; v++) {
		if (!moments_close(&got[v], &ref[v], 1e-6)) all_close = 0;
	}
	TASK_CHECK(all_close);

	free(begin);
	free(end);
	free(mid);
	free(got);
	free(ref);
	ufbx_free_geometry_cache(cache);
	return 0;
}

// -- registration -----------------------------------------------------------

const struct task_case task_cases[] = {
	{ "normal", "mcx_channel_moments", case_mcx_channel_moments },
	{ "normal", "memory_foldback_analytic", case_memory_foldback_analytic },
	{ "boundary", "kink_clamp_transform", case_kink_clamp_transform },
	{ "boundary", "invalid_inputs_preserve_output", case_invalid_inputs_preserve_output },
	{ "compatibility", "short_read_retry", case_short_read_retry },
	{ "compatibility", "preview_channel_sample_api", case_preview_channel_sample_api },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
