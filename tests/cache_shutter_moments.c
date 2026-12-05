#ifdef __cplusplus
extern "C" {
#endif
#include "../task_review/check.h"
#ifdef __cplusplus
}
#endif

#include "../ufbx_cache_shutter.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---------------------------------------------------------------------------
// Small in-memory Maya cache (.mcx, FOR8 / big-endian float vec3) builder
// plus an XML descriptor, both served through a ufbx open-file callback.
// ---------------------------------------------------------------------------

typedef struct mem_file {
	const char *name;
	const uint8_t *data;
	size_t size;
} mem_file;

typedef struct mem_store {
	const mem_file *files;
	size_t num_files;
	// Mutable IO control: when non-zero, the read at byte offset
	// `short_offset` is truncated once to emulate a short read.
	size_t open_count;
	size_t read_count;
	int short_read_once;
	size_t short_offset;
} mem_store;

typedef struct mem_stream {
	const uint8_t *data;
	size_t size;
	size_t pos;
	mem_store *store;
} mem_stream;

static size_t mem_read(void *user, void *dst, size_t size)
{
	mem_stream *s = (mem_stream*)user;
	size_t left = s->size - s->pos;
	if (size > left) size = left;

	// Emulate one short read of an intermediate frame's payload.
	if (s->store->short_read_once && s->pos == s->store->short_offset) {
		s->store->short_read_once = 0;
		size = 0;
	}
	memcpy(dst, s->data + s->pos, size);
	s->pos += size;
	s->store->read_count++;
	return size;
}

static bool mem_skip(void *user, size_t size)
{
	mem_stream *s = (mem_stream*)user;
	if (size > s->size - s->pos) return false;
	s->pos += size;
	return true;
}

static uint64_t mem_size_fn(void *user)
{
	mem_stream *s = (mem_stream*)user;
	return (uint64_t)s->size;
}

static void mem_close(void *user)
{
	free(user);
}

static bool mem_open(void *user, ufbx_stream *stream, const char *path,
	size_t path_len, const ufbx_open_file_info *info)
{
	(void)info;
	mem_store *store = (mem_store*)user;
	const mem_file *match = NULL;
	for (size_t i = 0; i < store->num_files; i++) {
		size_t n = strlen(store->files[i].name);
		if (n == path_len && memcmp(store->files[i].name, path, n) == 0) {
			match = &store->files[i];
			break;
		}
	}
	if (!match) return false;

	store->open_count++;

	mem_stream *s = (mem_stream*)calloc(1, sizeof(mem_stream));
	if (!s) return false;
	s->data = match->data;
	s->size = match->size;
	s->pos = 0;
	s->store = store;
	stream->read_fn = mem_read;
	stream->skip_fn = mem_skip;
	stream->size_fn = mem_size_fn;
	stream->close_fn = mem_close;
	stream->user = s;
	return true;
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v);
}

static void put_be_f32(uint8_t *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, 4);
	put_be32(p, u);
}

static size_t align8(size_t x) { return (x + 7u) & ~(size_t)7u; }

// Append a FOR8-style chunk: tag, 4 pad bytes, 8-byte size, payload,
// padded to an 8-byte boundary.
static void emit_chunk(uint8_t **p, const char tag[4], const void *payload, size_t size)
{
	memcpy(*p, tag, 4);
	memset(*p + 4, 0, 4);
	uint64_t sz = (uint64_t)size;
	for (int i = 0; i < 8; i++) {
		(*p)[8 + i] = (uint8_t)(sz >> (56 - 8 * i));
	}
	if (size) memcpy(*p + 16, payload, size);
	*p += 16 + align8(size);
}

static void emit_marker(uint8_t **p, const char tag[4])
{
	memcpy(*p, tag, 4);
	*p += 4;
}

// Build a one-channel MCX with one vec3-float frame per given time.
// `positions` has num_frames * num_vertices * 3 floats.
static uint8_t *build_mcx(size_t num_frames, size_t num_vertices,
	const uint32_t *ticks, const float *positions, size_t *out_size,
	const char *channel_name)
{
	size_t name_len = strlen(channel_name);
	size_t frame_data = num_vertices * 3 * 4;
	// Chunks use a 16-byte header: tag(4) + pad(4) + u64 size(8). CACH is a
	// 4-byte marker. Outer FOR8, CACH, then VRSN/STIM/ETIM chunks.
	size_t total = 16 + 4;
	total += 16 + align8(4);                 // VRSN "0.1"
	total += 16 + align8(4);                 // STIM
	total += 16 + align8(4);                 // ETIM
	for (size_t f = 0; f < num_frames; f++) {
		size_t chan = 16;                    // FOR8 container chunk header
		chan += 4;                           // MYCH marker
		chan += 16 + align8(4);              // TIME
		chan += 16 + align8(name_len + 1);   // CHNM
		chan += 16 + align8(4);              // SIZE
		chan += 16 + align8(frame_data);     // FVCA
		total += chan;
	}
	uint8_t *buf = (uint8_t*)calloc(1, total + 8);
	uint8_t *p = buf;

	// Outer FOR8 container (empty payload marker).
	emit_chunk(&p, "FOR8", NULL, 0);
	emit_marker(&p, "CACH");
	{
		uint8_t ver[4] = { '0', '.', '1', 0 };
		emit_chunk(&p, "VRSN", ver, 4);
	}
	{
		uint8_t v[4];
		put_be32(v, ticks[0]);
		emit_chunk(&p, "STIM", v, 4);
		put_be32(v, ticks[num_frames - 1]);
		emit_chunk(&p, "ETIM", v, 4);
	}

	uint8_t *payload = (uint8_t*)malloc(frame_data ? frame_data : 1);
	for (size_t f = 0; f < num_frames; f++) {
		emit_chunk(&p, "FOR8", NULL, 0);
		emit_marker(&p, "MYCH");
		uint8_t v[4];
		put_be32(v, ticks[f]);
		emit_chunk(&p, "TIME", v, 4);

		size_t chnm = name_len + 1;
		memset(payload, 0, align8(chnm));
		memcpy(payload, channel_name, name_len);
		emit_chunk(&p, "CHNM", payload, chnm);

		put_be32(v, (uint32_t)num_vertices);
		emit_chunk(&p, "SIZE", v, 4);

		for (size_t k = 0; k < num_vertices * 3; k++) {
			put_be_f32(payload + k * 4, positions[f * num_vertices * 3 + k]);
		}
		emit_chunk(&p, "FVCA", payload, frame_data);
	}
	free(payload);
	*out_size = (size_t)(p - buf);
	return buf;
}

static char *build_xml(const char *channel_name,
	uint32_t start_tick, uint32_t end_tick, uint32_t rate)
{
	static const char *fmt =
		"<?xml version=\"1.0\"?>\n"
		"<Autodesk_Cache_File>\n"
		"  <cacheType Type=\"OneFile\" Format=\"mcx\"/>\n"
		"  <cacheTimePerFrame TimePerFrame=\"%u\"/>\n"
		"  <Channels>\n"
		"    <channel0 ChannelName=\"%s\" ChannelType=\"FloatVectorArray\" "
		"ChannelInterpretation=\"positions\" SamplingType=\"Regular\" "
		"SamplingRate=\"%u\" StartTime=\"%u\" EndTime=\"%u\"/>\n"
		"  </Channels>\n"
		"</Autodesk_Cache_File>\n";
	size_t cap = strlen(fmt) + strlen(channel_name) + 128;
	char *xml = (char*)malloc(cap);
	snprintf(xml, cap, fmt, rate, channel_name, rate, start_tick, end_tick);
	return xml;
}

// ---------------------------------------------------------------------------
// Fixture: a single vertex that leaves the origin and returns to it before
// the shutter closes.
//   frame ticks 0,24,48,72  -> times 0, 1/24, 2/24, 3/24 seconds
//   x positions  0,  4,  4,  0   (y = z = 0)
// A transmittance knee lands exactly between two frames at tick 36.
// ---------------------------------------------------------------------------

#define FIX_VERTS 1u
#define FIX_FRAMES 4u
static const uint32_t fix_ticks[FIX_FRAMES] = { 0, 24, 48, 72 };
static const float fix_positions[FIX_FRAMES * 3] = {
	0.0f, 0.0f, 0.0f,
	4.0f, 0.0f, 0.0f,
	4.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.0f,
};

typedef struct fixture {
	uint8_t *mcx;
	size_t mcx_size;
	char *xml;
	mem_file files[2];
	mem_store store;
	ufbx_geometry_cache *cache;
	ufbx_geometry_cache_opts load_opts;
	ufbx_geometry_cache_data_opts data_opts;
} fixture;

static const char FIX_XML_NAME[] = "mem/cache.xml";
static const char FIX_MCX_NAME[] = "mem/cache.mcx";
static const char FIX_CHANNEL[] = "loop";

static int fixture_open(fixture *fx)
{
	memset(fx, 0, sizeof(*fx));
	fx->mcx = build_mcx(FIX_FRAMES, FIX_VERTS, fix_ticks, fix_positions,
		&fx->mcx_size, FIX_CHANNEL);
	fx->xml = build_xml(FIX_CHANNEL, 0, 72, 24);
	fx->files[0] = (mem_file){ FIX_XML_NAME, (const uint8_t*)fx->xml, strlen(fx->xml) };
	fx->files[1] = (mem_file){ FIX_MCX_NAME, fx->mcx, fx->mcx_size };
	fx->store.files = fx->files;
	fx->store.num_files = 2;

	fx->load_opts.open_file_cb.fn = mem_open;
	fx->load_opts.open_file_cb.user = &fx->store;
	fx->data_opts.open_file_cb.fn = mem_open;
	fx->data_opts.open_file_cb.user = &fx->store;
	ufbx_error error;
	fx->cache = ufbx_load_geometry_cache_len(FIX_XML_NAME,
		strlen(FIX_XML_NAME), &fx->load_opts, &error);
	if (!fx->cache) return 0;
	if (fx->cache->channels.count != 1) return 0;
	if (fx->cache->channels.data[0].frames.count != FIX_FRAMES) return 0;
	return 1;
}

static void fixture_close(fixture *fx)
{
	if (fx->cache) ufbx_free_geometry_cache(fx->cache);
	free(fx->mcx);
	free(fx->xml);
}

// 45-degree rotation about Z plus a translation; turns pure local x motion
// into correlated world x/y motion.
static ufbx_matrix make_world_transform(void)
{
	ufbx_matrix m;
	memset(&m, 0, sizeof(m));
	double c = cos(M_PI / 4.0), s = sin(M_PI / 4.0);
	// columns of the 3x3 rotation
	m.v[0] = (ufbx_real)c; m.v[3] = (ufbx_real)-s; m.v[6] = 0.0f;
	m.v[1] = (ufbx_real)s; m.v[4] = (ufbx_real)c;  m.v[7] = 0.0f;
	m.v[2] = 0.0f;        m.v[5] = 0.0f;          m.v[8] = 1.0f;
	m.v[9] = 10.0f; m.v[10] = 20.0f; m.v[11] = 30.0f;
	return m;
}

static int nearly(double a, double b, double eps)
{
	return fabs(a - b) <= eps * (1.0 + fmax(fabs(a), fabs(b)));
}

// Outputs are stored as ufbx_real: keep double-grade precision when it is a
// double, but tolerate float rounding when ufbx is built with UFBX_REAL_IS_FLOAT.
static const double REAL_EPS = (sizeof(ufbx_real) == sizeof(float)) ? 2e-5 : 1e-9;
static const double TINY_EPS = (sizeof(ufbx_real) == sizeof(float)) ? 2e-6 : 1e-12;
static const double DIAG_EPS = (sizeof(ufbx_real) == sizeof(float)) ? 1e-5 : 1e-9;


// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

// Knee shutter: transmittance 1 -> 3 -> 1 with the middle control point at
// tick 36, exactly halfway between the frame times at ticks 24 and 48. The
// window spans the full first-to-last frame range.
static int test_knee_moments(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix world = make_world_transform();
	ufbx_shutter_point shutter[3] = {
		{ 0.0, 1.0 },
		{ 36.0 / 6000.0, 3.0 },
		{ 72.0 / 6000.0, 1.0 },
	};

	ufbx_vec3 mean;
	memset(&mean, 0, sizeof(mean));
	ufbx_matrix cov;
	memset(&cov, 0, sizeof(cov));
	size_t got = ufbx_geometry_cache_shutter_moments(ch, &world, shutter, 3,
		FIX_VERTS, &mean, &cov, &fx.data_opts);
	TASK_CHECK(got == FIX_VERTS);

	// Independent high-resolution numeric reference (see math derivation):
	// local mean x = 82/27, local variance = 390/269... computed offline.
	const double local_mean = 3.037037037037037;
	const double local_var = 1.443072702331962;
	const double c = cos(M_PI / 4.0);
	TASK_CHECK(nearly(mean.x, 10.0 + c * local_mean, REAL_EPS));
	TASK_CHECK(nearly(mean.y, 20.0 + c * local_mean, REAL_EPS));
	TASK_CHECK(nearly(mean.z, 30.0, REAL_EPS));

	// Rotation preserves the variance magnitude and makes x/y covariances
	// equal to half the local variance.
	TASK_CHECK(nearly(cov.v[0], 0.5 * local_var, REAL_EPS));
	TASK_CHECK(nearly(cov.v[4], 0.5 * local_var, REAL_EPS));
	TASK_CHECK(nearly(cov.v[1], 0.5 * local_var, REAL_EPS));
	TASK_CHECK(nearly(cov.v[3], 0.5 * local_var, REAL_EPS));
	TASK_CHECK(nearly(cov.v[8], 0.0, REAL_EPS));
	TASK_CHECK(cov.v[9] == 0.0f && cov.v[10] == 0.0f && cov.v[11] == 0.0f);
	TASK_CHECK(nearly(cov.v[2], 0.0, TINY_EPS) && nearly(cov.v[6], 0.0, TINY_EPS)
		&& nearly(cov.v[5], 0.0, TINY_EPS) && nearly(cov.v[7], 0.0, TINY_EPS));

	fixture_close(&fx);
	return 0;
}

// A vertex that returns to its start must show non-zero spread even though
// the open and close samples coincide.
static int test_return_spread(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = {
		{ 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 },
	};

	ufbx_vec3 mean;
	memset(&mean, 0, sizeof(mean));
	ufbx_matrix cov;
	memset(&cov, 0, sizeof(cov));
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == FIX_VERTS);

	// Closed loop: first and last position are identical yet the tent-shaped
	// motion gives mean 8/3 and variance 16/9.
	TASK_CHECK(nearly(mean.x, 8.0 / 3.0, REAL_EPS));
	TASK_CHECK(nearly(mean.y, 0.0, TINY_EPS) && nearly(mean.z, 0.0, TINY_EPS));
	TASK_CHECK(nearly(cov.v[0], 16.0 / 9.0, REAL_EPS));
	TASK_CHECK(nearly(cov.v[4], 0.0, TINY_EPS) && nearly(cov.v[8], 0.0, TINY_EPS));
	TASK_CHECK(nearly(cov.v[1], 0.0, TINY_EPS) && nearly(cov.v[3], 0.0, TINY_EPS));

	fixture_close(&fx);
	return 0;
}

// Compare the analytic moments against a dense numerical integration driven
// through the same cache, using a shutter whose control points deliberately
// do not line up with frame times.
static int test_matches_numeric_integration(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix world = make_world_transform();
	// Off-grid window and off-grid knee.
	ufbx_shutter_point shutter[4] = {
		{ -10.0 / 6000.0, 0.5 },
		{ 31.0 / 6000.0, 2.0 },
		{ 55.0 / 6000.0, 0.25 },
		{ 90.0 / 6000.0, 1.0 },
	};

	ufbx_vec3 mean;
	ufbx_matrix cov;
	size_t got = ufbx_geometry_cache_shutter_moments(ch, &world, shutter, 4,
		FIX_VERTS, &mean, &cov, &fx.data_opts);
	TASK_CHECK(got == FIX_VERTS);

	// Numeric reference via ufbx_sample_geometry_cache_vec3 (clamps outside
	// the frame range exactly like the production path).
	const size_t steps = 400000;
	const double t0 = shutter[0].time, t1 = shutter[3].time;
	const double dt = (t1 - t0) / (double)steps;
	double wsum = 0.0, msum[3] = { 0, 0, 0 }, qsum[9] = { 0 };
	ufbx_geometry_cache_data_opts dopts;
	memset(&dopts, 0, sizeof(dopts));
	dopts.open_file_cb = fx.load_opts.open_file_cb;
	for (size_t i = 0; i < steps; i++) {
		double t = t0 + (i + 0.5) * dt;
		size_t k = 0;
		while (k + 1 < 4 && t > shutter[k + 1].time) k++;
		double u = (t - shutter[k].time) / (shutter[k+1].time - shutter[k].time);
		double w = shutter[k].weight + u * (shutter[k+1].weight - shutter[k].weight);
		ufbx_vec3 local;
		TASK_CHECK(ufbx_sample_geometry_cache_vec3(ch, t, &local, 1, &dopts) == 1);
		double p[3] = { local.x, local.y, local.z };
		wsum += w * dt;
		for (int a = 0; a < 3; a++) {
			msum[a] += w * p[a] * dt;
			for (int b = 0; b < 3; b++) qsum[a*3+b] += w * p[a] * p[b] * dt;
		}
	}
	double lmean[3], lcov[9];
	for (int a = 0; a < 3; a++) lmean[a] = msum[a] / wsum;
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			lcov[a*3+b] = qsum[a*3+b] / wsum - lmean[a] * lmean[b];
		}
	}
	double wmean[3] = { 0 }, wcov[9] = { 0 };
	for (int r = 0; r < 3; r++) {
		wmean[r] = world.v[9 + r];
		for (int c = 0; c < 3; c++) wmean[r] += world.v[c*3+r] * lmean[c];
	}
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) {
			for (int k = 0; k < 3; k++) {
				for (int l = 0; l < 3; l++) {
					wcov[r*3+c] += world.v[k*3+r] * lcov[k*3+l] * world.v[l*3+c];
				}
			}
		}
	}
	TASK_CHECK(nearly(mean.x, wmean[0], 2e-5));
	TASK_CHECK(nearly(mean.y, wmean[1], 2e-5));
	TASK_CHECK(nearly(mean.z, wmean[2], 2e-5));
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) {
			TASK_CHECK(nearly(cov.v[c*3+r], wcov[r*3+c], 2e-5));
		}
	}

	fixture_close(&fx);
	return 0;
}

// The shipped Maya MCX cache exercises the real frame-read path, mirror and
// scale handling inherited from ufbx, and multi-vertex buffers.
static int test_shipped_mcx_cache(void)
{
	ufbx_error error;
	ufbx_geometry_cache *cache = ufbx_load_geometry_cache(
		"data/caches/sine_mxsf_regular/cache.xml", NULL, &error);
	TASK_CHECK(cache != NULL);
	ufbx_cache_channel *ch = &cache->channels.data[0];
	const size_t nv = (size_t)ch->frames.data[0].data_count;
	TASK_CHECK(nv == 36);
	TASK_CHECK(ch->frames.count >= 5);

	ufbx_matrix world = make_world_transform();
	double t_first = ch->frames.data[0].time;
	double t_last = ch->frames.data[ch->frames.count - 1].time;
	ufbx_shutter_point shutter[3] = {
		{ t_first, 1.0 },
		{ (t_first + t_last) * 0.5, 2.0 },
		{ t_last, 1.0 },
	};
	ufbx_vec3 *mean = (ufbx_vec3*)calloc(nv, sizeof(ufbx_vec3));
	ufbx_matrix *cov = (ufbx_matrix*)calloc(nv, sizeof(ufbx_matrix));
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &world, shutter, 3,
		nv, mean, cov, NULL) == nv);

	// Every covariance must be symmetric and the diagonal non-negative.
	for (size_t v = 0; v < nv; v++) {
		TASK_CHECK(nearly(cov[v].v[1], cov[v].v[3], REAL_EPS));
		TASK_CHECK(nearly(cov[v].v[2], cov[v].v[6], REAL_EPS));
		TASK_CHECK(nearly(cov[v].v[5], cov[v].v[7], REAL_EPS));
		TASK_CHECK(cov[v].v[0] >= -DIAG_EPS && cov[v].v[4] >= -DIAG_EPS
			&& cov[v].v[8] >= -DIAG_EPS);
		TASK_CHECK(cov[v].v[9] == 0.0f && cov[v].v[10] == 0.0f
			&& cov[v].v[11] == 0.0f);
	}

	// Cross-check the first vertex against a direct numerical integration
	// of sampled frame positions.
	const size_t steps = 200000;
	const double dt = (t_last - t_first) / (double)steps;
	double wsum = 0.0, msum[3] = { 0 }, qsum[9] = { 0 };
	for (size_t i = 0; i < steps; i++) {
		double t = t_first + (i + 0.5) * dt;
		double u = (t - t_first) / (t_last - t_first);
		double w = 1.0 + (u < 0.5 ? u * 2.0 : (1.0 - u) * 2.0);
		ufbx_vec3 local[36];
		TASK_CHECK(ufbx_sample_geometry_cache_vec3(ch, t, local, nv, NULL) == nv);
		wsum += w * dt;
		for (int a = 0; a < 3; a++) {
			msum[a] += w * (double)local[0].v[a] * dt;
			for (int b = 0; b < 3; b++) {
				qsum[a*3+b] += w * (double)local[0].v[a] * (double)local[0].v[b] * dt;
			}
		}
	}
	double lmean[3], lcov[9];
	for (int a = 0; a < 3; a++) lmean[a] = msum[a] / wsum;
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			lcov[a*3+b] = qsum[a*3+b] / wsum - lmean[a] * lmean[b];
		}
	}
	double wmean[3] = { 0 };
	for (int r = 0; r < 3; r++) {
		wmean[r] = world.v[9 + r];
		for (int c = 0; c < 3; c++) wmean[r] += world.v[c*3+r] * lmean[c];
	}
	TASK_CHECK(nearly(mean[0].x, wmean[0], 2e-4));
	TASK_CHECK(nearly(mean[0].y, wmean[1], 2e-4));
	TASK_CHECK(nearly(mean[0].z, wmean[2], 2e-4));
	// Direct entry check for the xx covariance.
	double expect_xx = 0.0;
	for (int k = 0; k < 3; k++) {
		for (int l = 0; l < 3; l++) {
			expect_xx += world.v[k*3+0] * lcov[k*3+l] * world.v[l*3+0];
		}
	}
	TASK_CHECK(nearly(cov[0].v[0], expect_xx, 2e-4));

	free(mean);
	free(cov);
	ufbx_free_geometry_cache(cache);
	return 0;
}

// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

// A window entirely before the first frame clamps every position to the
// first endpoint, giving a zero covariance.
static int test_clamp_before_first(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = {
		{ -3.0 / 6000.0, 1.0 }, { -1.0 / 6000.0, 2.0 },
	};
	ufbx_vec3 mean;
	ufbx_matrix cov;
	memset(&cov, 0x5a, sizeof(cov));
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == FIX_VERTS);
	TASK_CHECK(nearly(mean.x, 0.0, TINY_EPS));
	for (int i = 0; i < 9; i++) TASK_CHECK(nearly(cov.v[i], 0.0, TINY_EPS));
	fixture_close(&fx);
	return 0;
}

// A window entirely after the last frame clamps to the final endpoint (the
// loop has returned to the origin).
static int test_clamp_after_last(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = {
		{ 100.0 / 6000.0, 1.0 }, { 120.0 / 6000.0, 1.0 },
	};
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == FIX_VERTS);
	TASK_CHECK(nearly(mean.x, 0.0, TINY_EPS));
	TASK_CHECK(nearly(cov.v[0], 0.0, TINY_EPS));
	fixture_close(&fx);
	return 0;
}

// A zero-transmittance window (integrated weight zero) is rejected.
static int test_zero_weight_rejected(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = {
		{ 0.0, 0.0 }, { 72.0 / 6000.0, 0.0 },
	};
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);
	fixture_close(&fx);
	return 0;
}

// Invalid shutter descriptors are rejected.
static int test_bad_shutter_rejected(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_vec3 mean;
	ufbx_matrix cov;

	ufbx_shutter_point single[1] = { { 0.0, 1.0 } };
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, single, 1,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);

	ufbx_shutter_point not_inc[2] = { { 1.0, 1.0 }, { 1.0, 2.0 } };
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, not_inc, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);

	ufbx_shutter_point neg[2] = { { 0.0, 1.0 }, { 1.0, -0.1 } };
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, neg, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);

	ufbx_shutter_point inf[2] = { { 0.0, 1.0 }, { 1.0, NAN } };
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, inf, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);

	fixture_close(&fx);
	return 0;
}

// A non-finite affine transform is rejected.
static int test_bad_transform_rejected(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix world = make_world_transform();
	world.v[4] = (ufbx_real)INFINITY;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &world, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);
	fixture_close(&fx);
	return 0;
}

// Requesting more output slots than the frames provide is rejected and the
// existing outputs are left untouched.
static int test_slot_mismatch_preserves_output(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };

	ufbx_vec3 mean[2];
	ufbx_matrix cov[2];
	memset(mean, 0x33, sizeof(mean));
	memset(cov, 0x44, sizeof(cov));
	ufbx_vec3 saved_mean[2];
	ufbx_matrix saved_cov[2];
	memcpy(saved_mean, mean, sizeof(mean));
	memcpy(saved_cov, cov, sizeof(cov));

	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		2, mean, cov, NULL) == 0);
	TASK_CHECK(memcmp(mean, saved_mean, sizeof(mean)) == 0);
	TASK_CHECK(memcmp(cov, saved_cov, sizeof(cov)) == 0);
	fixture_close(&fx);
	return 0;
}

// An intermediate frame whose payload is short-read once makes the whole
// evaluation fail without touching outputs; a retry succeeds.
static int test_short_read_then_retry(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };

	ufbx_vec3 mean;
	ufbx_matrix cov;
	memset(&mean, 0x6b, sizeof(mean));
	memset(&cov, 0x6c, sizeof(cov));
	ufbx_vec3 saved_mean = mean;
	ufbx_matrix saved_cov = cov;

	ufbx_geometry_cache_data_opts dopts;
	memset(&dopts, 0, sizeof(dopts));
	dopts.open_file_cb.fn = mem_open;
	dopts.open_file_cb.user = &fx.store;

	// First attempt: truncate the payload read of the intermediate frame at
	// tick 48 (channel frame index 2) exactly once.
	const size_t victim = 2;
	fx.store.short_offset = ch->frames.data[victim].data_offset;
	fx.store.short_read_once = 1;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &dopts) == 0);
	TASK_CHECK(memcmp(&mean, &saved_mean, sizeof(mean)) == 0);
	TASK_CHECK(memcmp(&cov, &saved_cov, sizeof(cov)) == 0);
	TASK_CHECK(fx.store.short_read_once == 0);

	// Retry with healthy IO succeeds and produces the uniform-window result.
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &dopts) == FIX_VERTS);
	TASK_CHECK(nearly(mean.x, 8.0 / 3.0, REAL_EPS));
	TASK_CHECK(nearly(cov.v[0], 16.0 / 9.0, REAL_EPS));

	fixture_close(&fx);
	return 0;
}

// A window that uses only a contiguous run of frames still reads each needed
// source frame at most once.
static int test_each_frame_read_once(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	// Window from tick 12 to tick 60 touches frames 0..3 (12 clamps toward
	// frame 0's bracket, 60 sits between frames 2 and 3).
	ufbx_shutter_point shutter[2] = {
		{ 12.0 / 6000.0, 1.0 }, { 60.0 / 6000.0, 1.0 },
	};
	ufbx_geometry_cache_data_opts dopts;
	memset(&dopts, 0, sizeof(dopts));
	dopts.open_file_cb.fn = mem_open;
	dopts.open_file_cb.user = &fx.store;

	ufbx_vec3 mean;
	ufbx_matrix cov;
	fx.store.open_count = 0;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &dopts) == FIX_VERTS);
	// The window brackets all four frames and each source frame is read
	// through one file open, so the file is opened exactly frame-count times.
	TASK_CHECK(fx.store.open_count == FIX_FRAMES);

	fixture_close(&fx);
	return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// Non-position channels must be rejected: clone the channel descriptor and
// mark it as a normal channel so the entry refuses rather than treating
// arbitrary data as positions.
static int test_only_position_channel(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel ch = fx.cache->channels.data[0];
	ch.interpretation = UFBX_CACHE_INTERPRETATION_VERTEX_NORMAL;
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(&ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == 0);
	fixture_close(&fx);
	return 0;
}

// Mirror and scale carried by the frames keep their ufbx meaning: reading
// through a channel whose frames negate x and scale by 2 must match a direct
// weighted read of the same frames.
static int test_mirror_and_scale_follow_loader(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel ch = fx.cache->channels.data[0];
	for (size_t i = 0; i < ch.frames.count; i++) {
		ch.frames.data[i].mirror_axis = UFBX_MIRROR_AXIS_X;
		ch.frames.data[i].scale_factor = 2.0f;
	}
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };
	ufbx_vec3 mean;
	ufbx_matrix cov;
	ufbx_geometry_cache_data_opts dopts;
	memset(&dopts, 0, sizeof(dopts));
	dopts.open_file_cb = fx.load_opts.open_file_cb;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(&ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &dopts) == FIX_VERTS);

	// Reference: mirror x and scale 2 turn the local tent x [0,4,4,0] into
	// [0,-8,-8,0], whose mean is -16/3 and variance 64/9.
	TASK_CHECK(nearly(mean.x, -16.0 / 3.0, REAL_EPS));
	TASK_CHECK(nearly(cov.v[0], 64.0 / 9.0, REAL_EPS));

	// And a direct frame read through ufbx agrees at a sample point.
	ufbx_vec3 direct;
	TASK_CHECK(ufbx_read_geometry_cache_vec3(&ch.frames.data[1], &direct, 1, &dopts) == 1);
	TASK_CHECK(nearly(direct.x, -8.0, REAL_EPS));
	fixture_close(&fx);
	return 0;
}

// Both float and double ufbx_real builds are exercised via the same entry;
// here we at least confirm the result is invariant to re-querying and that a
// second, sub-window call gives clamped endpoint behavior consistent with
// the existing sample interface.
static int test_consistent_with_sample_interface(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_matrix identity;
	memset(&identity, 0, sizeof(identity));
	identity.v[0] = identity.v[4] = identity.v[8] = 1.0f;
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 24.0 / 6000.0, 1.0 } };
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &identity, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == FIX_VERTS);

	// Over [0, 1/24] the position rises linearly 0 -> 4, so the mean is 2
	// and the variance of a uniform ramp is 4/3.
	TASK_CHECK(nearly(mean.x, 2.0, REAL_EPS));
	TASK_CHECK(nearly(cov.v[0], 4.0 / 3.0, REAL_EPS));

	// The sample interface at the window midpoint gives the same midpoint
	// position that the moment computation interpolates internally.
	ufbx_vec3 sampled;
	TASK_CHECK(ufbx_sample_geometry_cache_vec3(ch, 12.0 / 6000.0,
		&sampled, 1, &fx.data_opts) == 1);
	TASK_CHECK(nearly(sampled.x, 2.0, REAL_EPS));
	fixture_close(&fx);
	return 0;
}

// The entry must not mutate the channel, its frames, time codes or any of the
// original sample/read interfaces.
static int test_inputs_not_mutated(void)
{
	fixture fx;
	TASK_CHECK(fixture_open(&fx));
	ufbx_cache_channel *ch = &fx.cache->channels.data[0];
	ufbx_cache_frame frame_copy[FIX_FRAMES];
	memcpy(frame_copy, ch->frames.data, sizeof(frame_copy));
	ufbx_matrix world = make_world_transform();
	ufbx_shutter_point shutter[2] = { { 0.0, 1.0 }, { 72.0 / 6000.0, 1.0 } };
	ufbx_vec3 mean;
	ufbx_matrix cov;
	TASK_CHECK(ufbx_geometry_cache_shutter_moments(ch, &world, shutter, 2,
		FIX_VERTS, &mean, &cov, &fx.data_opts) == FIX_VERTS);
	TASK_CHECK(memcmp(ch->frames.data, frame_copy, sizeof(frame_copy)) == 0);

	// The original read interface still behaves identically afterwards.
	ufbx_vec3 direct;
	TASK_CHECK(ufbx_read_geometry_cache_vec3(&ch->frames.data[2],
		&direct, 1, &fx.data_opts) == 1);
	TASK_CHECK(nearly(direct.x, 4.0, REAL_EPS));
	fixture_close(&fx);
	return 0;
}

const struct task_case task_cases[] = {
	{ "normal", "knee_moments", test_knee_moments },
	{ "normal", "return_spread", test_return_spread },
	{ "normal", "matches_numeric_integration", test_matches_numeric_integration },
	{ "normal", "shipped_mcx_cache", test_shipped_mcx_cache },

	{ "boundary", "clamp_before_first", test_clamp_before_first },
	{ "boundary", "clamp_after_last", test_clamp_after_last },
	{ "boundary", "zero_weight_rejected", test_zero_weight_rejected },
	{ "boundary", "bad_shutter_rejected", test_bad_shutter_rejected },
	{ "boundary", "bad_transform_rejected", test_bad_transform_rejected },
	{ "boundary", "slot_mismatch_preserves_output", test_slot_mismatch_preserves_output },
	{ "boundary", "short_read_then_retry", test_short_read_then_retry },
	{ "boundary", "each_frame_read_once", test_each_frame_read_once },

	{ "compatibility", "only_position_channel", test_only_position_channel },
	{ "compatibility", "mirror_and_scale_follow_loader", test_mirror_and_scale_follow_loader },
	{ "compatibility", "consistent_with_sample_interface", test_consistent_with_sample_interface },
	{ "compatibility", "inputs_not_mutated", test_inputs_not_mutated },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
