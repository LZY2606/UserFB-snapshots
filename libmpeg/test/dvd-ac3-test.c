// DVD AC-3 over private_stream_1 regression tests.
// Streams are hand-built MPEG-2 PS packs/PES packets(no muxer, no PSM),
// except the compat control case which uses the existing ps muxer.

#include "mpeg-ps.h"
#include "mpeg-types.h"
#include "task_support/check.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

// AC-3 frame size in 16-bit words, [frmsizecod][fscod] (ATSC A/52 table 5.18)
static const uint16_t s_ac3_size[38][3] = {
	{ 64, 69, 96 }, { 64, 70, 96 }, { 80, 87, 120 }, { 80, 88, 120 },
	{ 96, 104, 144 }, { 96, 105, 144 }, { 112, 121, 168 }, { 112, 122, 168 },
	{ 128, 139, 192 }, { 128, 140, 192 }, { 160, 174, 240 }, { 160, 175, 240 },
	{ 192, 208, 288 }, { 192, 209, 288 }, { 224, 243, 336 }, { 224, 244, 336 },
	{ 256, 278, 384 }, { 256, 279, 384 }, { 320, 348, 480 }, { 320, 349, 480 },
	{ 384, 417, 576 }, { 384, 418, 576 }, { 448, 487, 672 }, { 448, 488, 672 },
	{ 512, 557, 768 }, { 512, 558, 768 }, { 640, 696, 960 }, { 640, 697, 960 },
	{ 768, 835, 1152 }, { 768, 836, 1152 }, { 896, 975, 1344 }, { 896, 976, 1344 },
	{ 1024, 1114, 1536 }, { 1024, 1115, 1536 }, { 1152, 1253, 1728 }, { 1152, 1254, 1728 },
	{ 1280, 1393, 1920 }, { 1280, 1394, 1920 },
};

#define PTS33 ((1ULL << 33) - 1)
#define STEP_48K 2880	// 1536*90000/48000
#define STEP_32K 4320	// 1536*90000/32000

/// build one AC-3 syncframe(bsid 8), payload filled with tag
static size_t ac3_frame(uint8_t* p, unsigned int fscod, unsigned int frmsizecod, uint8_t tag)
{
	size_t n = 2 * (size_t)s_ac3_size[frmsizecod][fscod];
	memset(p, tag, n);
	p[0] = 0x0b;
	p[1] = 0x77;
	p[4] = (uint8_t)((fscod << 6) | frmsizecod);
	p[5] = 0x40; // bsid 8
	return n;
}

static uint32_t payload_sum(const uint8_t* p, size_t n)
{
	uint32_t h = 0;
	size_t i;
	for (i = 0; i < n; i++)
		h = h * 31 + p[i];
	return h;
}

// hand-built program stream
struct psb_t
{
	uint8_t data[1 << 16];
	size_t len;
};

static void psb_put(struct psb_t* b, const void* p, size_t n)
{
	memcpy(b->data + b->len, p, n);
	b->len += n;
}

static void psb_pack(struct psb_t* b)
{
	static const uint8_t pack[] = {
		0x00, 0x00, 0x01, 0xba, 0x44, 0x00, 0x04, 0x00, 0x04, 0x01, 0x01, 0x89, 0xc3, 0xf8 };
	psb_put(b, pack, sizeof(pack));
}

/// append one private_stream_1 PES with a raw body
static void psb_pes(struct psb_t* b, int has_pts, uint64_t pts, const uint8_t* body, size_t n)
{
	uint8_t h[14];
	size_t hl = has_pts ? 5 : 0;
	size_t len = 3 + hl + n; // flags(2) + header_data_length(1) + header + body

	h[0] = 0x00; h[1] = 0x00; h[2] = 0x01; h[3] = 0xbd;
	h[4] = (uint8_t)(len >> 8);
	h[5] = (uint8_t)len;
	h[6] = 0x80;
	h[7] = has_pts ? 0x80 : 0x00; // PTS_DTS_flags '10'
	h[8] = (uint8_t)hl;
	if (has_pts)
	{
		h[9] = (uint8_t)(0x20 | (((pts >> 30) & 0x07) << 1) | 0x01);
		h[10] = (uint8_t)(pts >> 22);
		h[11] = (uint8_t)(((pts >> 14) & 0xfe) | 0x01);
		h[12] = (uint8_t)(pts >> 7);
		h[13] = (uint8_t)((pts << 1) & 0xfe);
	}
	psb_put(b, h, 9 + hl);
	psb_put(b, body, n);
}

/// append one private_stream_1 PES with a DVD AC-3 private header
static void psb_ac3_pes(struct psb_t* b, int has_pts, uint64_t pts,
	uint8_t substream, uint8_t frame_headers, uint16_t pointer, const uint8_t* payload, size_t n)
{
	uint8_t body[8192];
	body[0] = substream;
	body[1] = frame_headers;
	body[2] = (uint8_t)(pointer >> 8);
	body[3] = (uint8_t)pointer;
	memcpy(body + 4, payload, n);
	psb_pes(b, has_pts, pts, body, 4 + n);
}

#define CAP_MAX 128
struct capture_t
{
	int count;
	int bad;
	int stream[CAP_MAX];
	int codec[CAP_MAX];
	int64_t pts[CAP_MAX];
	int64_t dts[CAP_MAX];
	size_t len[CAP_MAX];
	uint32_t sum[CAP_MAX];
};

static int onframe(void* p, int stream, int codec, int flags, int64_t pts, int64_t dts, const void* data, size_t bytes)
{
	struct capture_t* c = (struct capture_t*)p;
	(void)flags;
	if (c->count < CAP_MAX)
	{
		c->stream[c->count] = stream;
		c->codec[c->count] = codec;
		c->pts[c->count] = pts;
		c->dts[c->count] = dts;
		c->len[c->count] = bytes;
		c->sum[c->count] = payload_sum((const uint8_t*)data, bytes);
	}
	else
	{
		c->bad = 1;
	}
	c->count++;
	return 0;
}

/// feed data in chunk-byte slices; 0-ok(all consumed), <0-error
static int feed(struct ps_demuxer_t* ps, const uint8_t* p, size_t n, size_t chunk)
{
	size_t off = 0;
	int r;
	if (0 == chunk)
		chunk = n;
	while (off < n)
	{
		size_t m = n - off < chunk ? n - off : chunk;
		r = ps_demuxer_input(ps, p + off, m);
		if (r < 0 || (size_t)r != m)
			return -1;
		off += m;
	}
	return 0;
}

static struct ps_demuxer_t* dvd_demuxer(struct capture_t* c)
{
	struct ps_demuxer_t* ps = ps_demuxer_create(onframe, c);
	if (ps && 0 != ps_demuxer_enable_dvd_ac3(ps))
	{
		ps_demuxer_destroy(ps);
		return NULL;
	}
	return ps;
}

// muxer capture(compat control)
struct mcap_t
{
	unsigned char data[16384];
	size_t n;
};

static void* mcap_alloc(void* p, size_t n) { (void)p; return malloc(n); }
static void mcap_free(void* p, void* b) { (void)p; free(b); }
static int mcap_write(void* p, int stream, void* b, size_t n)
{
	struct mcap_t* c = (struct mcap_t*)p;
	(void)stream;
	if (n > sizeof(c->data) - c->n)
		return -1;
	memcpy(c->data + c->n, b, n);
	c->n += n;
	return 0;
}

// ---------------------------------------------------------------------------
// group: substreams
// ---------------------------------------------------------------------------

/// two AC-3 substreams interleaved PES by PES
static int test_interleaved_substreams(void)
{
	uint8_t f0[256], f1[256], g0[256], g1[256];
	size_t n0, n1, m0, m1;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n0 = ac3_frame(f0, 0, 0, 0xa0); // 48kHz, 128 bytes
	n1 = ac3_frame(f1, 0, 0, 0xa1);
	m0 = ac3_frame(g0, 2, 0, 0xb0); // 32kHz, 192 bytes
	m1 = ac3_frame(g1, 2, 0, 0xb1);

	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 90000, 0x80, 1, 1, f0, n0);
	psb_ac3_pes(&b, 1, 180000, 0x81, 1, 1, g0, m0);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f1, n1);
	psb_ac3_pes(&b, 0, 0, 0x81, 1, 1, g1, m1);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	// physical completion order: f0, g0, f1, g1
	TASK_CHECK(4 == c.count && 0 == c.bad);
	TASK_CHECK(c.stream[0] == 0xbd80 && c.stream[1] == 0xbd81 && c.stream[2] == 0xbd80 && c.stream[3] == 0xbd81);
	TASK_CHECK(c.codec[0] == PSI_STREAM_AUDIO_AC3 && c.codec[3] == PSI_STREAM_AUDIO_AC3);
	TASK_CHECK(c.len[0] == n0 && c.len[1] == m0 && c.len[2] == n1 && c.len[3] == m1);
	TASK_CHECK(c.pts[0] == 90000 && c.pts[1] == 180000);
	TASK_CHECK(c.pts[2] == 90000 + STEP_48K && c.pts[3] == 180000 + STEP_32K);
	TASK_CHECK(c.dts[0] == c.pts[0] && c.dts[3] == c.pts[3]);
	TASK_CHECK(c.sum[0] == payload_sum(f0, n0) && c.sum[1] == payload_sum(g0, m0));
	TASK_CHECK(c.sum[2] == payload_sum(f1, n1) && c.sum[3] == payload_sum(g1, m1));
	return 0;
}

/// non AC-3 substreams are skipped by whole PES
static int test_skip_other_substreams(void)
{
	static const uint8_t junk1[] = { 0x20, 0xde, 0xad, 0xbe, 0xef, 0x00, 0x11, 0x22 };
	static const uint8_t junk2[] = { 0xa0, 0x01, 0x02, 0x03, 0x04 };
	static const uint8_t junk3[] = { 0x88, 0x77, 0x66 };
	uint8_t f[256];
	size_t n;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n = ac3_frame(f, 0, 0, 0xc0);
	b.len = 0;
	psb_pack(&b);
	psb_pes(&b, 0, 0, junk1, sizeof(junk1)); // substream 0x20
	psb_pes(&b, 1, 777, junk2, sizeof(junk2)); // substream 0xa0
	psb_pes(&b, 0, 0, junk3, sizeof(junk3)); // substream 0x88
	psb_ac3_pes(&b, 1, 1000, 0x87, 1, 1, f, n);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(1 == c.count);
	TASK_CHECK(0xbd87 == c.stream[0]);
	TASK_CHECK(1000 == c.pts[0] && 1000 == c.dts[0]);
	TASK_CHECK(c.len[0] == n && c.sum[0] == payload_sum(f, n));
	return 0;
}

/// one syncframe split across three PES packets
static int test_frame_spans_three_pes(void)
{
	uint8_t f[256];
	size_t n;
	struct psb_t b1, b2, b3;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n = ac3_frame(f, 0, 0, 0xd0); // 128 bytes: 50 + 50 + 28
	b1.len = b2.len = b3.len = 0;
	psb_pack(&b1);
	psb_ac3_pes(&b1, 1, 270000, 0x82, 1, 1, f, 50);
	psb_ac3_pes(&b2, 1, 999999, 0x82, 0, 0, f + 50, 50); // continuation pts must be ignored
	psb_ac3_pes(&b3, 0, 0, 0x82, 0, 0, f + 100, n - 100);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b1.data, b1.len, 0));
	TASK_CHECK(0 == feed(ps, b2.data, b2.len, 0));
	TASK_CHECK(0 == c.count); // not delivered before completion
	TASK_CHECK(0 == feed(ps, b3.data, b3.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(1 == c.count);
	TASK_CHECK(0xbd82 == c.stream[0]);
	TASK_CHECK(270000 == c.pts[0] && 270000 == c.dts[0]);
	TASK_CHECK(c.len[0] == n && c.sum[0] == payload_sum(f, n));
	return 0;
}

/// file starts with a continuation: orphan bytes are dropped
static int test_orphan_bytes_dropped(void)
{
	static const uint8_t junk[] = { 0x55, 0x66, 0x77, 0x11, 0x22 };
	uint8_t f[256];
	uint8_t head[160];
	size_t n;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n = ac3_frame(f, 0, 0, 0xe0); // 128 bytes
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 0, 0, junk, sizeof(junk)); // pure continuation, no partial held
	// 9 orphan bytes then the first 100 bytes of the frame(pointer counts from
	// the byte after the pointer field, one-based)
	memset(head, 0x99, 9);
	memcpy(head + 9, f, 100);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 10, head, 109);
	psb_ac3_pes(&b, 0, 0, 0x80, 0, 0, f + 100, n - 100);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(1 == c.count);
	TASK_CHECK(PTS_NO_VALUE == c.pts[0] && PTS_NO_VALUE == c.dts[0]);
	TASK_CHECK(c.len[0] == n && c.sum[0] == payload_sum(f, n)); // orphan bytes not included
	return 0;
}

// ---------------------------------------------------------------------------
// group: timestamps
// ---------------------------------------------------------------------------

/// pts anchors and 48kHz frame duration advance
static int test_anchor_and_advance(void)
{
	uint8_t f[5][128];
	uint8_t both[256];
	size_t n;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;
	int i;

	for (i = 0; i < 5; i++)
		n = ac3_frame(f[i], 0, 0, (uint8_t)(0x10 + i));
	memcpy(both, f[0], n);
	memcpy(both + n, f[1], n);

	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 90000, 0x80, 2, 1, both, 2 * n); // two frames start here
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f[2], n);
	psb_ac3_pes(&b, 1, 200000, 0x80, 1, 1, f[3], n); // new anchor
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f[4], n);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(5 == c.count);
	TASK_CHECK(c.pts[0] == 90000 && c.pts[1] == 90000 + STEP_48K && c.pts[2] == 90000 + 2 * STEP_48K);
	TASK_CHECK(c.pts[3] == 200000 && c.pts[4] == 200000 + STEP_48K);
	for (i = 0; i < 5; i++)
		TASK_CHECK(c.dts[i] == c.pts[i]);
	TASK_CHECK(c.sum[0] == payload_sum(f[0], n) && c.sum[4] == payload_sum(f[4], n));
	return 0;
}

/// first frame completes from a continuation, second frame carries the pts
static int test_continuation_first_then_pts(void)
{
	uint8_t f0[128], f1[128], f2[128];
	size_t n0, n1, n2;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n0 = ac3_frame(f0, 0, 0, 0x21);
	n1 = ac3_frame(f1, 0, 0, 0x22);
	n2 = ac3_frame(f2, 0, 0, 0x23);

	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f0, 60); // no pts yet
	psb_ac3_pes(&b, 1, 123456, 0x80, 0, 0, f0 + 60, n0 - 60); // continuation pts ignored
	psb_ac3_pes(&b, 1, 300000, 0x80, 1, 1, f1, n1);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f2, n2);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(3 == c.count);
	TASK_CHECK(PTS_NO_VALUE == c.pts[0] && PTS_NO_VALUE == c.dts[0]);
	TASK_CHECK(300000 == c.pts[1] && 300000 == c.dts[1]);
	TASK_CHECK(c.pts[2] == 300000 + STEP_48K && c.dts[2] == c.pts[2]);
	TASK_CHECK(c.sum[0] == payload_sum(f0, n0) && c.sum[1] == payload_sum(f1, n1));
	return 0;
}

/// 44.1kHz long sequence: floor(n*1536*90000/44100) from the anchor, 2^33 wrap
static int test_long_sequence_44k1_wrap(void)
{
	enum { N = 20 };
	uint8_t f[256]; // 44.1kHz frame is 138 bytes
	uint8_t* frames;
	size_t n;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;
	uint64_t anchor;
	int i, wrapped;

	n = ac3_frame(f, 1, 0, 0x33); // 44.1kHz, 138 bytes
	frames = (uint8_t*)malloc(n * N);
	TASK_CHECK(NULL != frames);
	for (i = 0; i < N; i++)
	{
		memcpy(frames + i * n, f, n);
		frames[i * n + 6] = (uint8_t)i; // tag each frame
	}

	anchor = (1ULL << 33) - 4000; // close to the 33-bit wrap
	b.len = 0;
	psb_pack(&b);
	for (i = 0; i < N; i++)
		psb_ac3_pes(&b, 0 == i, anchor, 0x80, 1, 1, frames + i * n, n);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(N == c.count);
	wrapped = 0;
	for (i = 0; i < N; i++)
	{
		uint64_t expect = (anchor + (uint64_t)i * (1536 * 90000) / 44100) & PTS33;
		TASK_CHECK((uint64_t)c.pts[i] == expect);
		TASK_CHECK(c.dts[i] == c.pts[i]);
		TASK_CHECK(c.len[i] == n && c.sum[i] == payload_sum(frames + i * n, n));
		if (c.pts[i] < (int64_t)anchor)
			wrapped = 1;
	}
	TASK_CHECK(wrapped); // sequence crossed 2^33
	// floor from the anchor, not per-frame truncated accumulation:
	// 2*138240000/44100 == 6269, while 2*floor(138240000/44100) == 6268
	TASK_CHECK((uint64_t)c.pts[2] == ((anchor + 6269) & PTS33));
	free(frames);
	return 0;
}

/// sample rate change requires a new anchor
static int test_sample_rate_change(void)
{
	uint8_t f48[128], g32[192], g32b[192];
	size_t n48, n32, n32b;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n48 = ac3_frame(f48, 0, 0, 0x41); // 48kHz
	n32 = ac3_frame(g32, 2, 0, 0x42); // 32kHz
	n32b = ac3_frame(g32b, 2, 0, 0x43);

	// rate change without a new anchor: error
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 90000, 0x80, 1, 1, f48, n48);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, g32, n32);
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(ps_demuxer_input(ps, b.data, b.len) < 0);
	ps_demuxer_destroy(ps);

	// rate change with a new anchor: ok
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 90000, 0x80, 1, 1, f48, n48);
	psb_ac3_pes(&b, 1, 95000, 0x80, 1, 1, g32, n32);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, g32b, n32b);
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	TASK_CHECK(3 == c.count);
	TASK_CHECK(c.pts[0] == 90000 && c.pts[1] == 95000 && c.pts[2] == 95000 + STEP_32K);
	TASK_CHECK(c.len[0] == n48 && c.len[1] == n32 && c.len[2] == n32b);
	return 0;
}

// ---------------------------------------------------------------------------
// group: boundaries
// ---------------------------------------------------------------------------

/// byte-by-byte input: private header and frame header split at input edges
static int test_byte_by_byte(void)
{
	uint8_t f0[128], f1[128], g0[192];
	size_t n0, n1, m0;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;
	size_t off;

	n0 = ac3_frame(f0, 0, 0, 0x51);
	n1 = ac3_frame(f1, 0, 0, 0x52);
	m0 = ac3_frame(g0, 2, 0, 0x53); // 192 bytes, spans two PES

	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 1000, 0x80, 1, 1, f0, n0);
	psb_ac3_pes(&b, 1, 2000, 0x81, 1, 1, g0, 70);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f1, n1);
	psb_ac3_pes(&b, 0, 0, 0x81, 0, 0, g0 + 70, m0 - 70);

	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	for (off = 0; off < b.len; off++)
		TASK_CHECK(1 == ps_demuxer_input(ps, b.data + off, 1));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);

	// completion order: f0, f1, then g0
	TASK_CHECK(3 == c.count);
	TASK_CHECK(c.stream[0] == 0xbd80 && c.stream[1] == 0xbd80 && c.stream[2] == 0xbd81);
	TASK_CHECK(c.pts[0] == 1000 && c.pts[1] == 1000 + STEP_48K && c.pts[2] == 2000);
	TASK_CHECK(c.len[2] == m0 && c.sum[2] == payload_sum(g0, m0));
	TASK_CHECK(c.sum[0] == payload_sum(f0, n0) && c.sum[1] == payload_sum(f1, n1));
	return 0;
}

/// enable/finish call semantics and residual data detection
static int test_enable_finish_semantics(void)
{
	uint8_t f[128];
	size_t n;
	struct psb_t b;
	struct capture_t c;
	struct ps_demuxer_t* ps;

	n = ac3_frame(f, 0, 0, 0x61);

	// enable is idempotent before input; a trailing complete frame is
	// delivered without waiting for the next PES; input stops after finish
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 5000, 0x80, 1, 1, f, n);
	memset(&c, 0, sizeof(c));
	ps = ps_demuxer_create(onframe, &c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == ps_demuxer_enable_dvd_ac3(ps));
	TASK_CHECK(0 == ps_demuxer_enable_dvd_ac3(ps)); // repeated enable: ok
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(1 == c.count && 5000 == c.pts[0]); // not swallowed at stream end
	TASK_CHECK(ps_demuxer_enable_dvd_ac3(ps) < 0); // too late: input started
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps)); // repeated finish: ok
	TASK_CHECK(ps_demuxer_input(ps, b.data, 1) < 0); // input after finish
	ps_demuxer_destroy(ps);

	// residual partial frame at finish: error
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f, 100);
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len, 0));
	TASK_CHECK(0 == c.count);
	TASK_CHECK(ps_demuxer_finish_dvd_ac3(ps) < 0);
	ps_demuxer_destroy(ps);

	// incomplete PES at finish: error
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 1, 5000, 0x80, 1, 1, f, n);
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, b.data, b.len - 30, 0)); // PES body cut short
	TASK_CHECK(ps_demuxer_finish_dvd_ac3(ps) < 0);
	ps_demuxer_destroy(ps);

	// finish without enable: error
	ps = ps_demuxer_create(onframe, &c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(ps_demuxer_finish_dvd_ac3(ps) < 0);
	ps_demuxer_destroy(ps);
	return 0;
}

/// one bad stream per check; the demuxer must report a negative input result
static int expect_bad_stream(const struct psb_t* b)
{
	struct capture_t c;
	struct ps_demuxer_t* ps;
	int r;
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	if (!ps)
		return 1;
	r = ps_demuxer_input(ps, b->data, b->len);
	ps_demuxer_destroy(ps);
	return r < 0 ? 0 : 1;
}

/// illegal private headers and pointer/frame mismatches
static int test_bad_private_headers(void)
{
	uint8_t f[128], g[128];
	size_t n, m;
	uint8_t bad[128];
	struct psb_t b;
	static const uint8_t short_body[] = { 0x80, 0x01, 0x00 }; // truncated private header

	n = ac3_frame(f, 0, 0, 0x71);
	m = ac3_frame(g, 0, 0, 0x72);

	// private header shorter than 4 bytes
	b.len = 0;
	psb_pack(&b);
	psb_pes(&b, 0, 0, short_body, sizeof(short_body));
	TASK_CHECK(0 == expect_bad_stream(&b));

	// frame count without pointer
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 0, f, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// pointer without frame count
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 0, 1, f, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// pointer outside the PES
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 100, f, 10);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// pointer does not land on a syncframe
	memset(bad, 0, sizeof(bad));
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, bad, sizeof(bad));
	TASK_CHECK(0 == expect_bad_stream(&b));

	// frame count larger than the real starts
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 2, 1, f, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// frame count smaller than the real starts
	{
		uint8_t two[256];
		memcpy(two, f, n);
		memcpy(two + n, g, m);
		b.len = 0;
		psb_pack(&b);
		psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, two, n + m);
		TASK_CHECK(0 == expect_bad_stream(&b));
	}

	// reserved sample rate(fscod 3)
	memcpy(bad, f, n);
	bad[4] = 0xc0;
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, bad, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// illegal frame size code(63)
	memcpy(bad, f, n);
	bad[4] = 0x3f;
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, bad, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// E-AC-3(bsid 16) is out of scope
	memcpy(bad, f, n);
	bad[5] = 0x80;
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, bad, n);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// continuation runs past the frame end(no 0x0b77 resync allowed:
	// the junk continuation below is itself a valid syncframe)
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f, 100);
	psb_ac3_pes(&b, 0, 0, 0x80, 0, 0, g, m);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// new frame announced while the previous frame is incomplete
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f, 100);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, g, m);
	TASK_CHECK(0 == expect_bad_stream(&b));

	// pointer lands inside the incomplete previous frame
	b.len = 0;
	psb_pack(&b);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 1, f, 100);
	psb_ac3_pes(&b, 0, 0, 0x80, 1, 10, g, m);
	TASK_CHECK(0 == expect_bad_stream(&b));
	return 0;
}

/// compat control: normal audio from the existing muxer keeps working
static int test_compat_muxer_audio(void)
{
	struct mcap_t m;
	struct capture_t c;
	struct ps_demuxer_t* ps;
	int i, t;

	memset(&m, 0, sizeof(m));
	{
		struct ps_muxer_func_t io;
		struct ps_muxer_t* w;
		io.alloc = mcap_alloc;
		io.free = mcap_free;
		io.write = mcap_write;
		w = ps_muxer_create(&io, &m);
		TASK_CHECK(NULL != w);
		t = ps_muxer_add_stream(w, PSI_STREAM_AUDIO_G711A, NULL, 0);
		TASK_CHECK(t > 0);
		for (i = 0; i < 3; i++)
		{
			unsigned char payload[160];
			memset(payload, 17 + i, sizeof(payload));
			TASK_CHECK(0 == ps_muxer_input(w, t, 0, 90000 + i * 1800, 90000 + i * 1800, payload, sizeof(payload)));
		}
		ps_muxer_destroy(w);
	}
	TASK_CHECK(m.n > 0);

	// demux with dvd ac-3 mode enabled: normal audio path unchanged
	memset(&c, 0, sizeof(c));
	ps = dvd_demuxer(&c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, m.data, m.n, 7)); // small chunks like the baseline
	TASK_CHECK(0 == ps_demuxer_finish_dvd_ac3(ps));
	ps_demuxer_destroy(ps);
	TASK_CHECK(3 == c.count);
	for (i = 0; i < 3; i++)
	{
		TASK_CHECK(PSI_STREAM_AUDIO_G711A == c.codec[i]);
		TASK_CHECK(160 == c.len[i]);
		TASK_CHECK(c.pts[i] == 90000 + i * 1800 && c.dts[i] == c.pts[i]);
	}

	// and without the mode, as before
	memset(&c, 0, sizeof(c));
	ps = ps_demuxer_create(onframe, &c);
	TASK_CHECK(NULL != ps);
	TASK_CHECK(0 == feed(ps, m.data, m.n, 0));
	ps_demuxer_destroy(ps);
	TASK_CHECK(3 == c.count && PSI_STREAM_AUDIO_G711A == c.codec[0]);
	return 0;
}

// muxer io callbacks are defined next to struct mcap_t above

const struct task_case task_cases[] = {
	{ "substreams", "interleaved_substreams", test_interleaved_substreams },
	{ "substreams", "skip_other_substreams", test_skip_other_substreams },
	{ "substreams", "frame_spans_three_pes", test_frame_spans_three_pes },
	{ "substreams", "orphan_bytes_dropped", test_orphan_bytes_dropped },
	{ "timestamps", "anchor_and_advance", test_anchor_and_advance },
	{ "timestamps", "continuation_first_then_pts", test_continuation_first_then_pts },
	{ "timestamps", "long_sequence_44k1_wrap", test_long_sequence_44k1_wrap },
	{ "timestamps", "sample_rate_change", test_sample_rate_change },
	{ "boundaries", "byte_by_byte", test_byte_by_byte },
	{ "boundaries", "enable_finish_semantics", test_enable_finish_semantics },
	{ "boundaries", "bad_private_headers", test_bad_private_headers },
	{ "boundaries", "compat_muxer_audio", test_compat_muxer_audio },
};
const size_t task_case_count = ARRAY_SIZE(task_cases);
