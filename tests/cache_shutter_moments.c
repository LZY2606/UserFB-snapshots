// Regression tests for `ufbx_cache_sample_shutter_moments()` (ufbx_cache_shutter.c).
//
// Uses an in-memory geometry cache served through a custom open-file callback
// plus the shipped MCX cache under `data/caches/`. Reference moments are
// computed independently by dense Simpson integration over the existing
// `ufbx_sample_geometry_cache_vec3()` sampling API.

#include "task_review/check.h"

#include "ufbx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// -- In-memory geometry cache ------------------------------------------------

typedef struct {
	const void *data;
	size_t size;
	unsigned num_opens;
	unsigned fail_opens;       // upcoming opens that fail outright (missing file)
	unsigned short_on_open;    // open index to serve a short read, ~0u = disabled
	int short_remaining;
	size_t short_bytes;        // bytes served by the sabotaged read
	int short_active;
} mem_cache;

typedef struct {
	mem_cache *mc;
	size_t pos;
} mem_stream;

static mem_stream g_mem_stream;

static size_t mem_read(void *user, void *data, size_t size)
{
	mem_stream *ms = (mem_stream *)user;
	mem_cache *mc = ms->mc;
	size_t avail = mc->size - ms->pos;
	size_t n = size < avail ? size : avail;
	if (mc->short_active && n > mc->short_bytes) n = mc->short_bytes;
	memcpy(data, (const char *)mc->data + ms->pos, n);
	ms->pos += n;
	mc->short_active = 0;
	return n;
}

static bool mem_skip(void *user, size_t size)
{
	mem_stream *ms = (mem_stream *)user;
	if (size > ms->mc->size - ms->pos) return false;
	ms->pos += size;
	return true;
}

static bool mem_open(void *user, ufbx_stream *stream, const char *path, size_t path_len, const ufbx_open_file_info *info)
{
	mem_cache *mc = (mem_cache *)user;
	(void)path, (void)path_len, (void)info;
	unsigned open_ix = mc->num_opens++;
	if (mc->fail_opens > 0) {
		mc->fail_opens--;
		return false;
	}
	if (open_ix == mc->short_on_open && mc->short_remaining > 0) {
		mc->short_remaining--;
		mc->short_active = 1;
	}
	g_mem_stream.mc = mc;
	g_mem_stream.pos = 0;
	stream->read_fn = mem_read;
	stream->skip_fn = mem_skip;
	stream->size_fn = NULL;
	stream->close_fn = NULL;
	stream->user = &g_mem_stream;
	return true;
}

// -- Short test cache: 2 vertices, 4 irregularly timed frames -----------------

#define MEM_NV 2
#define MEM_NF 4

static const double mem_frame_times[MEM_NF] = { 0.0, 0.4, 0.9, 1.5 };

// Vertex 0 moves out along +x and is back at its start point at t=0.9, before
// the last frame. Vertex 1 moves in y/z and ends with a step in -x.
static const double mem_positions[MEM_NF][MEM_NV][3] = {
	{ { 0.0, 0.0, 0.0 }, { 0.0, 2.0, 1.0 } },
	{ { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 1.0 } },
	{ { 0.0, 0.0, 0.0 }, { 0.0, 1.5, 2.0 } },
	{ { 0.0, 0.0, 0.0 }, { -1.0, 1.5, 2.0 } },
};

static ufbx_cache_frame mem_frames[MEM_NF];
static ufbx_cache_channel mem_channel;
static mem_cache g_mc;

static void setup_mem_channel(void)
{
	for (size_t i = 0; i < MEM_NF; i++) {
		ufbx_cache_frame *f = &mem_frames[i];
		memset(f, 0, sizeof(*f));
		f->channel.data = "pTestShape";
		f->channel.length = 10;
		f->time = mem_frame_times[i];
		f->filename.data = "mem_cache";
		f->filename.length = 9;
		f->file_format = UFBX_CACHE_FILE_FORMAT_UNKNOWN;
		f->mirror_axis = UFBX_MIRROR_AXIS_NONE;
		f->scale_factor = 1.0f;
		f->data_format = UFBX_CACHE_DATA_FORMAT_VEC3_DOUBLE;
		f->data_encoding = UFBX_CACHE_DATA_ENCODING_LITTLE_ENDIAN;
		f->data_offset = i * sizeof(mem_positions[0]);
		f->data_count = MEM_NV;
		f->data_element_bytes = sizeof(double) * 3;
		f->data_total_bytes = sizeof(mem_positions[0]);
	}
	memset(&mem_channel, 0, sizeof(mem_channel));
	mem_channel.name.data = "pTestShape";
	mem_channel.name.length = 10;
	mem_channel.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_POSITION;
	mem_channel.frames.data = mem_frames;
	mem_channel.frames.count = MEM_NF;
	mem_channel.mirror_axis = UFBX_MIRROR_AXIS_NONE;
	mem_channel.scale_factor = 1.0f;

	memset(&g_mc, 0, sizeof(g_mc));
	g_mc.data = mem_positions;
	g_mc.size = sizeof(mem_positions);
	g_mc.short_on_open = ~0u;
}

static ufbx_geometry_cache_data_opts mem_opts(void)
{
	ufbx_geometry_cache_data_opts opts;
	memset(&opts, 0, sizeof(opts));
	opts.open_file_cb.fn = mem_open;
	opts.open_file_cb.user = &g_mc;
	return opts;
}

// Shutter curve: kink at t=0.65 which falls strictly between the frames at
// t=0.4 and t=0.9, interval spans past both the first and the last frame.
static const double sh_times[3] = { -0.2, 0.65, 1.8 };
static const double sh_vals[3] = { 0.5, 1.0, 0.25 };

// Rotation about Z by 0.7 rad scaled by 2, plus a translation: local x motion
// leaks into world y, producing a nonzero xy covariance.
static ufbx_matrix test_matrix(void)
{
	ufbx_matrix m;
	double c = cos(0.7), s = sin(0.7), k = 2.0;
	memset(&m, 0, sizeof(m));
	m.m00 = (ufbx_real)(k * c); m.m10 = (ufbx_real)(k * s); m.m20 = 0.0f;
	m.m01 = (ufbx_real)(-k * s); m.m11 = (ufbx_real)(k * c); m.m21 = 0.0f;
	m.m02 = 0.0f; m.m12 = 0.0f; m.m22 = (ufbx_real)k;
	m.m03 = 5.0f; m.m13 = -3.0f; m.m23 = 1.0f;
	return m;
}

static ufbx_matrix identity_matrix(void)
{
	ufbx_matrix m;
	memset(&m, 0, sizeof(m));
	m.m00 = m.m11 = m.m22 = 1.0f;
	return m;
}

// -- Independent reference: dense Simpson integration over the sample API ----

static void ref_shutter_moments(const ufbx_cache_channel *ch, const ufbx_matrix *m,
	const double *times, const double *vals, size_t num_ctl, size_t nv,
	const ufbx_geometry_cache_data_opts *opts,
	double *out_center, double *out_cov)
{
	const double t0 = times[0], t1 = times[num_ctl - 1];
	const int steps = 20000;
	const double h = (t1 - t0) / steps;
	double w_sum = 0.0;
	double *s1 = (double *)calloc(nv * 3, sizeof(double));
	double *s2 = (double *)calloc(nv * 6, sizeof(double));
	ufbx_vec3 *buf = (ufbx_vec3 *)malloc(nv * sizeof(ufbx_vec3));
	for (int i = 0; i <= steps; i++) {
		double t = t0 + h * (double)i;
		size_t k = 0;
		while (k + 1 < num_ctl && times[k + 1] < t) k++;
		if (k + 1 >= num_ctl) k = num_ctl - 2;
		double w = vals[k] + (vals[k + 1] - vals[k]) * (t - times[k]) / (times[k + 1] - times[k]);
		double cw = (i == 0 || i == steps) ? 1.0 : (i & 1) ? 4.0 : 2.0;
		ufbx_sample_geometry_cache_vec3(ch, t, buf, nv, opts);
		double cw_w = cw * w;
		w_sum += cw_w;
		for (size_t v = 0; v < nv; v++) {
			double p[3] = { (double)buf[v].x, (double)buf[v].y, (double)buf[v].z };
			s1[v * 3 + 0] += cw_w * p[0];
			s1[v * 3 + 1] += cw_w * p[1];
			s1[v * 3 + 2] += cw_w * p[2];
			s2[v * 6 + 0] += cw_w * p[0] * p[0];
			s2[v * 6 + 1] += cw_w * p[0] * p[1];
			s2[v * 6 + 2] += cw_w * p[0] * p[2];
			s2[v * 6 + 3] += cw_w * p[1] * p[1];
			s2[v * 6 + 4] += cw_w * p[1] * p[2];
			s2[v * 6 + 5] += cw_w * p[2] * p[2];
		}
	}
	const double a[3][3] = {
		{ (double)m->m00, (double)m->m01, (double)m->m02 },
		{ (double)m->m10, (double)m->m11, (double)m->m12 },
		{ (double)m->m20, (double)m->m21, (double)m->m22 },
	};
	const double tr[3] = { (double)m->m03, (double)m->m13, (double)m->m23 };
	for (size_t v = 0; v < nv; v++) {
		double mean[3], cov[3][3];
		for (int i = 0; i < 3; i++) mean[i] = s1[v * 3 + i] / w_sum;
		cov[0][0] = s2[v * 6 + 0] / w_sum - mean[0] * mean[0];
		cov[0][1] = s2[v * 6 + 1] / w_sum - mean[0] * mean[1];
		cov[0][2] = s2[v * 6 + 2] / w_sum - mean[0] * mean[2];
		cov[1][0] = cov[0][1];
		cov[1][1] = s2[v * 6 + 3] / w_sum - mean[1] * mean[1];
		cov[1][2] = s2[v * 6 + 4] / w_sum - mean[1] * mean[2];
		cov[2][0] = cov[0][2];
		cov[2][1] = cov[1][2];
		cov[2][2] = s2[v * 6 + 5] / w_sum - mean[2] * mean[2];
		for (int i = 0; i < 3; i++) {
			out_center[v * 3 + i] = a[i][0] * mean[0] + a[i][1] * mean[1] + a[i][2] * mean[2] + tr[i];
		}
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				double sum = 0.0;
				for (int k2 = 0; k2 < 3; k2++) {
					for (int l = 0; l < 3; l++) {
						sum += a[i][k2] * cov[k2][l] * a[j][l];
					}
				}
				out_cov[v * 6 + (i <= j ? i * 3 + j - (i * (i + 1)) / 2 : j * 3 + i - (j * (j + 1)) / 2)] = sum;
			}
		}
	}
	free(s1);
	free(s2);
	free(buf);
}

static int check_close(double actual, double ref, double tol)
{
	return fabs(actual - ref) <= tol * (1.0 + fabs(ref));
}

static int check_moments_close(const ufbx_cache_shutter_moments *moments,
	const double *ref_center, const double *ref_cov, size_t nv, double tol)
{
	for (size_t v = 0; v < nv; v++) {
		const ufbx_cache_shutter_moments *mo = &moments[v];
		const double *rc = ref_center + v * 3;
		const double *rk = ref_cov + v * 6;
		TASK_CHECK(check_close(mo->center_x, rc[0], tol));
		TASK_CHECK(check_close(mo->center_y, rc[1], tol));
		TASK_CHECK(check_close(mo->center_z, rc[2], tol));
		TASK_CHECK(check_close(mo->cov_xx, rk[0], tol));
		TASK_CHECK(check_close(mo->cov_xy, rk[1], tol));
		TASK_CHECK(check_close(mo->cov_xz, rk[2], tol));
		TASK_CHECK(check_close(mo->cov_yy, rk[3], tol));
		TASK_CHECK(check_close(mo->cov_yz, rk[4], tol));
		TASK_CHECK(check_close(mo->cov_zz, rk[5], tol));
		TASK_CHECK(mo->cov_xy == mo->cov_yx);
		TASK_CHECK(mo->cov_xz == mo->cov_zx);
		TASK_CHECK(mo->cov_yz == mo->cov_zy);
	}
	return 0;
}

// -- normal ------------------------------------------------------------------

static int case_normal_foldback_kink(void)
{
	setup_mem_channel();
	ufbx_geometry_cache_data_opts opts = mem_opts();
	ufbx_matrix m = test_matrix();
	ufbx_shutter_curve curve = { sh_times, sh_vals, 3 };

	ufbx_cache_shutter_moments moments[MEM_NV];
	memset(moments, 0, sizeof(moments));
	size_t r = ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, moments, MEM_NV, &opts);
	TASK_CHECK(r == MEM_NV);

	double ref_center[MEM_NV * 3], ref_cov[MEM_NV * 6];
	ref_shutter_moments(&mem_channel, &m, sh_times, sh_vals, 3, MEM_NV, &opts, ref_center, ref_cov);
	TASK_CHECK(check_moments_close(moments, ref_center, ref_cov, MEM_NV, 1e-6) == 0);

	// The transform rotates local x motion into world xy correlation.
	TASK_CHECK(ref_cov[1] > 1e-2);
	TASK_CHECK(moments[0].cov_xy > 1e-2);

	// Vertex 0 ends exactly where it started, but the exposure center must
	// reflect the mid-shutter excursion, not the endpoints.
	TASK_CHECK(mem_positions[0][0][0] == mem_positions[MEM_NF - 1][0][0]);
	TASK_CHECK(fabs(moments[0].center_x - 5.0) > 0.05);
	TASK_CHECK(fabs(moments[0].center_y - -3.0) > 0.05);
	return 0;
}

static int case_normal_frame_reads(void)
{
	setup_mem_channel();
	ufbx_geometry_cache_data_opts opts = mem_opts();
	ufbx_matrix m = identity_matrix();

	// Shutter spanning the whole frame range: every frame read exactly once.
	ufbx_shutter_curve curve = { sh_times, sh_vals, 3 };
	ufbx_cache_shutter_moments moments[MEM_NV];
	g_mc.num_opens = 0;
	size_t r = ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, moments, MEM_NV, &opts);
	TASK_CHECK(r == MEM_NV);
	TASK_CHECK(g_mc.num_opens == MEM_NF);

	// Interior shutter [0.5, 1.2] only needs frames at 0.4, 0.9 and 1.5.
	const double t2[3] = { 0.5, 0.8, 1.2 };
	const double v2[3] = { 1.0, 0.5, 1.0 };
	ufbx_shutter_curve curve2 = { t2, v2, 3 };
	g_mc.num_opens = 0;
	r = ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve2, moments, MEM_NV, &opts);
	TASK_CHECK(r == MEM_NV);
	TASK_CHECK(g_mc.num_opens == 3);

	double ref_center[MEM_NV * 3], ref_cov[MEM_NV * 6];
	ref_shutter_moments(&mem_channel, &m, t2, v2, 3, MEM_NV, &opts, ref_center, ref_cov);
	TASK_CHECK(check_moments_close(moments, ref_center, ref_cov, MEM_NV, 1e-6) == 0);
	return 0;
}

// -- boundary ----------------------------------------------------------------

static void fill_sentinel(ufbx_cache_shutter_moments *moments, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		moments[i].center_x = moments[i].center_y = moments[i].center_z = -777.0;
		moments[i].cov_xx = moments[i].cov_xy = moments[i].cov_xz = -777.0;
		moments[i].cov_yx = moments[i].cov_yy = moments[i].cov_yz = -777.0;
		moments[i].cov_zx = moments[i].cov_zy = moments[i].cov_zz = -777.0;
	}
}

static int case_boundary_invalid_inputs(void)
{
	setup_mem_channel();
	ufbx_geometry_cache_data_opts opts = mem_opts();
	ufbx_matrix m = test_matrix();
	ufbx_shutter_curve curve = { sh_times, sh_vals, 3 };

	ufbx_cache_shutter_moments out[MEM_NV], sentinel[MEM_NV];
	fill_sentinel(sentinel, MEM_NV);

#define CHECK_FAIL(ch, mat, cv, num) do { \
		fill_sentinel(out, MEM_NV); \
		TASK_CHECK(ufbx_cache_sample_shutter_moments((ch), (mat), (cv), out, (num), &opts) == 0); \
		TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0); \
	} while (0)

	// Shutter curve with too few control points.
	ufbx_shutter_curve c_short = { sh_times, sh_vals, 1 };
	CHECK_FAIL(&mem_channel, &m, &c_short, MEM_NV);

	// Non-strictly-increasing control times.
	const double t_flat[3] = { 0.0, 0.5, 0.5 };
	ufbx_shutter_curve c_flat = { t_flat, sh_vals, 3 };
	CHECK_FAIL(&mem_channel, &m, &c_flat, MEM_NV);

	// Negative transmission value.
	const double v_neg[3] = { 0.5, -0.25, 0.5 };
	ufbx_shutter_curve c_neg = { sh_times, v_neg, 3 };
	CHECK_FAIL(&mem_channel, &m, &c_neg, MEM_NV);

	// Zero total transmission weight.
	const double v_zero[3] = { 0.0, 0.0, 0.0 };
	ufbx_shutter_curve c_zero = { sh_times, v_zero, 3 };
	CHECK_FAIL(&mem_channel, &m, &c_zero, MEM_NV);

	// Non-finite transform.
	ufbx_matrix bad_m = test_matrix();
	bad_m.m10 = (ufbx_real)NAN;
	CHECK_FAIL(&mem_channel, &bad_m, &curve, MEM_NV);

	// Insufficient output slots.
	CHECK_FAIL(&mem_channel, &m, &curve, MEM_NV - 1);

	// Channel without frames.
	ufbx_cache_channel empty = mem_channel;
	empty.frames.count = 0;
	CHECK_FAIL(&empty, &m, &curve, MEM_NV);

	// Non-position channel.
	ufbx_cache_channel normals = mem_channel;
	normals.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_NORMAL;
	CHECK_FAIL(&normals, &m, &curve, MEM_NV);

	// Inconsistent vertex count between frames.
	mem_frames[2].data_count = MEM_NV + 1;
	CHECK_FAIL(&mem_channel, &m, &curve, MEM_NV);
	mem_frames[2].data_count = MEM_NV;

	// NULL arguments.
	fill_sentinel(out, MEM_NV);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(NULL, &m, &curve, out, MEM_NV, &opts) == 0);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, NULL, &curve, out, MEM_NV, &opts) == 0);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, &m, NULL, out, MEM_NV, &opts) == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);

	// The channel is still fully usable after all the failures.
	fill_sentinel(out, MEM_NV);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, out, MEM_NV, &opts) == MEM_NV);

#undef CHECK_FAIL
	return 0;
}

static int case_boundary_short_read_retry(void)
{
	setup_mem_channel();
	ufbx_geometry_cache_data_opts opts = mem_opts();
	ufbx_matrix m = test_matrix();
	ufbx_shutter_curve curve = { sh_times, sh_vals, 3 };

	ufbx_cache_shutter_moments out[MEM_NV], sentinel[MEM_NV];
	fill_sentinel(sentinel, MEM_NV);

	// Sabotage the read of the middle frame at t=0.4 (second frame read):
	// the first read of that frame serves only a single vertex.
	g_mc.short_on_open = 1;
	g_mc.short_remaining = 1;
	g_mc.short_bytes = sizeof(double) * 3;
	fill_sentinel(out, MEM_NV);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, out, MEM_NV, &opts) == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);

	// Retrying the same evaluation with a healthy source succeeds.
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, out, MEM_NV, &opts) == MEM_NV);
	double ref_center[MEM_NV * 3], ref_cov[MEM_NV * 6];
	ref_shutter_moments(&mem_channel, &m, sh_times, sh_vals, 3, MEM_NV, &opts, ref_center, ref_cov);
	TASK_CHECK(check_moments_close(out, ref_center, ref_cov, MEM_NV, 1e-6) == 0);

	// A missing frame file also fails without touching the outputs.
	g_mc.fail_opens = 1;
	fill_sentinel(out, MEM_NV);
	TASK_CHECK(ufbx_cache_sample_shutter_moments(&mem_channel, &m, &curve, out, MEM_NV, &opts) == 0);
	TASK_CHECK(memcmp(out, sentinel, sizeof(out)) == 0);
	return 0;
}

// -- compatibility -----------------------------------------------------------

static int case_compat_mcx_cache(void)
{
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(
		"data/caches/sine_mxsf_regular/cache.xml", NULL, &error);
	TASK_CHECK(cache != NULL);
	TASK_CHECK(cache->channels.count >= 1);

	ufbx_matrix m = test_matrix();
	for (size_t ci = 0; ci < cache->channels.count; ci++) {
		const ufbx_cache_channel *ch = &cache->channels.data[ci];
		TASK_CHECK(ch->interpretation == UFBX_CACHE_INTERPRETATION_VERTEX_POSITION);
		TASK_CHECK(ch->frames.count >= 5);
		const size_t nv = ch->frames.data[0].data_count;
		TASK_CHECK(nv > 0);

		const double f0 = ch->frames.data[0].time;
		const double f1 = ch->frames.data[1].time;
		const double f2 = ch->frames.data[2].time;
		const double fl = ch->frames.data[ch->frames.count - 1].time;

		// Kink exactly between the second and third frame, shutter interval
		// spanning past both the first and the last frame.
		const double st[3] = { f0 - 0.3 * (f1 - f0), 0.5 * (f1 + f2), fl + 0.25 * (f1 - f0) };
		const double sv[3] = { 0.4, 1.0, 0.2 };
		ufbx_shutter_curve curve = { st, sv, 3 };

		ufbx_cache_shutter_moments *moments = (ufbx_cache_shutter_moments *)malloc(nv * sizeof(*moments));
		double *ref_center = (double *)malloc(nv * 3 * sizeof(double));
		double *ref_cov = (double *)malloc(nv * 6 * sizeof(double));
		TASK_CHECK(moments != NULL && ref_center != NULL && ref_cov != NULL);

		TASK_CHECK(ufbx_cache_sample_shutter_moments(ch, &m, &curve, moments, nv, NULL) == nv);
		ref_shutter_moments(ch, &m, st, sv, 3, nv, NULL, ref_center, ref_cov);
		TASK_CHECK(check_moments_close(moments, ref_center, ref_cov, nv, 1e-5) == 0);

		// The sine cache actually moves during the shutter.
		TASK_CHECK(ref_cov[0] + ref_cov[3] + ref_cov[5] > 1e-6);

		free(moments);
		free(ref_center);
		free(ref_cov);
	}

	ufbx_free_geometry_cache(cache);
	return 0;
}

// -- registration ------------------------------------------------------------

const struct task_case task_cases[] = {
	{ "normal", "foldback_kink_correlation", case_normal_foldback_kink },
	{ "normal", "frame_reads_and_interior_shutter", case_normal_frame_reads },
	{ "boundary", "invalid_inputs_preserve_outputs", case_boundary_invalid_inputs },
	{ "boundary", "short_read_retry", case_boundary_short_read_retry },
	{ "compatibility", "mcx_cache_channels", case_compat_mcx_cache },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
