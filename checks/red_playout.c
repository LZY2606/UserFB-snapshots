/**
 * @file red_playout.c  RFC 2198 RED receive path regression tests
 *
 * Copyright (C) 2010 Creytiv.com
 *
 * All inputs are hand built in memory; there is no network, sound card or
 * real timer involved. A microsecond clock is driven manually.
 */
#include <string.h>
#include <re_types.h>
#include <re_fmt.h>
#include <re_mem.h>
#include <re_mbuf.h>
#include <re_rtp.h>
#include <re_jbuf.h>
#include "../task_support/check.h"


#define SSRC     42u
#define AUDIO_PT 96u
#define RED_PT   122u
#define RATE     8000u
#define PTIME    160u
#define SLOT_US  (PTIME * 1000000u / RATE)  /* 20000 us */
#define DELAY_US 60000ull
#define DEPTH    2u
#define WINDOW   8u


/** One hand built RED block; the last entry is the primary block. */
struct wblock {
	uint8_t pt;
	uint16_t off;       /**< 0 for the primary block */
	const uint8_t *pl;
	size_t len;
};


static struct jbuf_red_conf std_conf(uint16_t window, uint16_t depth)
{
	struct jbuf_red_conf c;

	memset(&c, 0, sizeof(c));
	c.ssrc          = SSRC;
	c.audio_pt      = AUDIO_PT;
	c.red_pt        = RED_PT;
	c.rate          = RATE;
	c.ptime_ticks   = PTIME;
	c.delay_us      = DELAY_US;
	c.history_depth = depth;
	c.window        = window;
	return c;
}


/** Build an RTP packet (header plus payload) in a fresh mbuf, pos = 0. */
static struct mbuf *rtp_packet(uint32_t ssrc, uint8_t pt, uint16_t seq,
			       uint32_t ts, bool marker,
			       const uint8_t *pl, size_t plen)
{
	struct rtp_header hdr;
	struct mbuf *mb = mbuf_alloc(RTP_HEADER_SIZE + plen + 8);

	if (!mb)
		return NULL;

	memset(&hdr, 0, sizeof(hdr));
	hdr.ver  = RTP_VERSION;
	hdr.pt   = pt;
	hdr.seq  = seq;
	hdr.ts   = ts;
	hdr.ssrc = ssrc;
	hdr.m    = marker;

	if (rtp_hdr_encode(mb, &hdr))
		goto fail;
	if (plen && mbuf_write_mem(mb, pl, plen))
		goto fail;

	mb->pos = 0;
	return mb;

fail:
	mem_deref(mb);
	return NULL;
}


/** Encode an RFC 2198 RED payload (4-byte chain + 1-byte primary head). */
static int red_write(struct mbuf *mb, const struct wblock *bv, size_t n)
{
	size_t i;
	int err = 0;

	for (i = 0; i < n; ++i) {
		if (i == n - 1) {
			err = mbuf_write_u8(mb, bv[i].pt & 0x7f);
			if (err)
				return err;
		}
		else {
			uint8_t h[4];

			h[0] = 0x80 | (bv[i].pt & 0x7f);
			h[1] = (bv[i].off >> 6) & 0xff;
			h[2] = (uint8_t)(((bv[i].off & 0x3f) << 2) |
					 ((bv[i].len >> 8) & 0x03));
			h[3] = (uint8_t)(bv[i].len & 0xff);

			err = mbuf_write_mem(mb, h, sizeof(h));
			if (err)
				return err;
		}
	}

	for (i = 0; i < n; ++i) {
		if (bv[i].len && mbuf_write_mem(mb, bv[i].pl, bv[i].len))
			return err;
	}

	return 0;
}


static struct mbuf *red_packet(uint16_t seq, uint32_t ts, bool marker,
			       const struct wblock *bv, size_t n)
{
	struct mbuf *payload, *wire;

	payload = mbuf_alloc(256);
	if (!payload)
		return NULL;

	if (red_write(payload, bv, n)) {
		mem_deref(payload);
		return NULL;
	}
	payload->pos = 0;

	wire = rtp_packet(SSRC, RED_PT, seq, ts, marker,
			  mbuf_buf(payload), mbuf_get_left(payload));
	mem_deref(payload);
	return wire;
}


/** Decode the RTP header and hand the remaining payload to the jbuf. */
static int put_wire(struct jbuf *jb, struct mbuf *wire, uint64_t now)
{
	struct rtp_header hdr;
	int err;

	memset(&hdr, 0, sizeof(hdr));
	err = rtp_hdr_decode(&hdr, wire);
	if (err)
		return err;

	return jbuf_put_red(jb, &hdr, wire, now);
}


static int frame_eq(const struct jbuf_frame *f, uint16_t seq, uint32_t ts,
		    bool marker, bool redundant, const char *audio,
		    size_t len)
{
	if (f->hdr.seq != seq)
		return 0;
	if (f->hdr.ts != ts)
		return 0;
	if (f->hdr.pt != AUDIO_PT)
		return 0;
	if (f->hdr.ssrc != SSRC)
		return 0;
	if (f->hdr.m != marker)
		return 0;
	if (f->redundant != redundant)
		return 0;
	if (!f->mb || mbuf_get_left(f->mb) != len)
		return 0;
	if (len && memcmp(mbuf_buf(f->mb), audio, len))
		return 0;
	return 1;
}


/* ------------------------------------------------------------------ */
/* red_wire group                                                      */
/* ------------------------------------------------------------------ */

static int test_wire_ranges(void)
{
	static const uint8_t r1[] = {'r', '1'};
	static const uint8_t r2[] = {'r', '2', '2'};
	static const uint8_t pp[] = {'P', 'R', 'I', 'M'};
	struct wblock bv[3] = {
		{AUDIO_PT, 320, r1, sizeof(r1)},
		{AUDIO_PT, 160, r2, sizeof(r2)},
		{AUDIO_PT, 0,   pp, sizeof(pp)},
	};
	struct mbuf *wire = red_packet(10, 1000, true, bv, 3);
	struct rtp_header hdr;
	struct red_msg msg;
	size_t payload_pos;
	int err;

	TASK_CHECK(wire != NULL);
	memset(&hdr, 0, sizeof(hdr));
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, wire));
	TASK_CHECK(hdr.pt == RED_PT);

	payload_pos = wire->pos;
	memset(&msg, 0, sizeof(msg));
	err = red_msg_decode(&msg, wire, DEPTH);
	TASK_CHECK(0 == err);
	TASK_CHECK(msg.count == 3);

	/* Parser must not move the mbuf position. */
	TASK_CHECK(wire->pos == payload_pos);

	TASK_CHECK(msg.blockv[0].pt == AUDIO_PT);
	TASK_CHECK(msg.blockv[0].ts_offset == 320);
	TASK_CHECK(msg.blockv[0].len == sizeof(r1));
	TASK_CHECK(0 == memcmp(wire->buf + msg.blockv[0].start, r1,
			       sizeof(r1)));

	TASK_CHECK(msg.blockv[1].ts_offset == 160);
	TASK_CHECK(msg.blockv[1].len == sizeof(r2));
	TASK_CHECK(0 == memcmp(wire->buf + msg.blockv[1].start, r2,
			       sizeof(r2)));

	/* Last block is the primary with offset zero and the remainder. */
	TASK_CHECK(msg.blockv[2].ts_offset == 0);
	TASK_CHECK(msg.blockv[2].len == sizeof(pp));
	TASK_CHECK(0 == memcmp(wire->buf + msg.blockv[2].start, pp,
			       sizeof(pp)));

	red_msg_deinit(&msg);
	mem_deref(wire);
	return 0;
}


static int test_wire_primary_only(void)
{
	static const uint8_t pp[] = {'o', 'n', 'l', 'y'};
	struct wblock bv[1] = {{AUDIO_PT, 0, pp, sizeof(pp)}};
	struct mbuf *wire = red_packet(7, 700, false, bv, 1);
	struct rtp_header hdr;
	struct red_msg msg;

	TASK_CHECK(wire != NULL);
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, wire));
	memset(&msg, 0, sizeof(msg));
	TASK_CHECK(0 == red_msg_decode(&msg, wire, 0));
	TASK_CHECK(msg.count == 1);
	TASK_CHECK(msg.blockv[0].ts_offset == 0);
	TASK_CHECK(msg.blockv[0].len == sizeof(pp));
	red_msg_deinit(&msg);
	mem_deref(wire);
	return 0;
}


static int test_wire_truncated(void)
{
	struct mbuf *mb = mbuf_alloc(8);
	struct red_msg msg;

	TASK_CHECK(mb != NULL);
	/* Start of a 4-byte redundant header with only two bytes present. */
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x80 | AUDIO_PT));
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x00));
	mb->pos = 0;

	memset(&msg, 0, sizeof(msg));
	TASK_CHECK(EBADMSG == red_msg_decode(&msg, mb, DEPTH));
	TASK_CHECK(msg.blockv == NULL && msg.count == 0);

	/* No primary header at all. */
	mbuf_rewind(mb);
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x80 | AUDIO_PT));
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x00));
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x10));
	TASK_CHECK(0 == mbuf_write_u8(mb, 0x02));
	mb->pos = 0;
	TASK_CHECK(EBADMSG == red_msg_decode(&msg, mb, DEPTH));

	mem_deref(mb);
	return 0;
}


static int test_wire_bad_length_and_empty(void)
{
	static const uint8_t pl[] = {'a', 'b', 'c'};
	struct mbuf *mb = mbuf_alloc(16);
	struct red_msg msg;
	uint8_t h[4];

	TASK_CHECK(mb != NULL);

	/* Redundant header claims 10 bytes but only 3 follow. */
	h[0] = 0x80 | AUDIO_PT;
	h[1] = 0;
	h[2] = (uint8_t)((0 << 2) | (10 >> 8));
	h[3] = (uint8_t)(10 & 0xff);
	TASK_CHECK(0 == mbuf_write_mem(mb, h, 4));
	TASK_CHECK(0 == mbuf_write_u8(mb, AUDIO_PT));   /* primary head */
	TASK_CHECK(0 == mbuf_write_mem(mb, pl, 3));
	mb->pos = 0;
	memset(&msg, 0, sizeof(msg));
	TASK_CHECK(EBADMSG == red_msg_decode(&msg, mb, DEPTH));

	/* Zero length redundant block. */
	mbuf_rewind(mb);
	h[2] = 0; h[3] = 0;
	TASK_CHECK(0 == mbuf_write_mem(mb, h, 4));
	TASK_CHECK(0 == mbuf_write_u8(mb, AUDIO_PT));
	TASK_CHECK(0 == mbuf_write_mem(mb, pl, 3));
	mb->pos = 0;
	TASK_CHECK(EBADMSG == red_msg_decode(&msg, mb, DEPTH));

	/* Empty primary: redundant payload consumes every remaining byte. */
	mbuf_rewind(mb);
	h[2] = (uint8_t)((0 << 2) | (sizeof(pl) >> 8));
	h[3] = (uint8_t)(sizeof(pl) & 0xff);
	TASK_CHECK(0 == mbuf_write_mem(mb, h, 4));
	TASK_CHECK(0 == mbuf_write_u8(mb, AUDIO_PT));
	TASK_CHECK(0 == mbuf_write_mem(mb, pl, 3));
	mb->pos = 0;
	TASK_CHECK(EBADMSG == red_msg_decode(&msg, mb, DEPTH));

	mem_deref(mb);
	return 0;
}


static int test_wire_depth(void)
{
	static const uint8_t a[] = {'x'};
	struct wblock bv[4] = {
		{AUDIO_PT, 480, a, 1},
		{AUDIO_PT, 320, a, 1},
		{AUDIO_PT, 160, a, 1},
		{AUDIO_PT, 0,   a, 1},
	};
	struct mbuf *wire = red_packet(20, 2000, false, bv, 4);
	struct rtp_header hdr;
	struct red_msg msg;

	TASK_CHECK(wire != NULL);
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, wire));

	memset(&msg, 0, sizeof(msg));
	TASK_CHECK(EOVERFLOW == red_msg_decode(&msg, wire, DEPTH));

	/* Same wire is acceptable with a deeper configuration. */
	TASK_CHECK(0 == red_msg_decode(&msg, wire, 3));
	TASK_CHECK(msg.count == 4);
	red_msg_deinit(&msg);
	mem_deref(wire);
	return 0;
}


/* ------------------------------------------------------------------ */
/* slot_precedence group                                               */
/* ------------------------------------------------------------------ */

static int test_late_primary_replaces(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t r[] = {'R', '1', '1'};
	static const uint8_t p[] = {'P', '1', '1'};
	static const uint8_t anchor[] = {'A', '0'};
	static const uint8_t p12[] = {'P', '1', '2'};
	struct wblock bv[3] = {
		{AUDIO_PT, 160, r, sizeof(r)},
		{AUDIO_PT, 0,   p12, sizeof(p12)},
	};
	struct mbuf *w0, *wred, *wp;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w0 = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, sizeof(anchor));
	TASK_CHECK(w0 && 0 == put_wire(jb, w0, now));
	mem_deref(w0);

	/* RED for seq 12 carrying a redundant copy of seq 11. */
	wred = red_packet(12, 1320, false, bv, 2);
	TASK_CHECK(wred && 0 == put_wire(jb, wred, now + SLOT_US));
	mem_deref(wred);

	/* Late primary of seq 11 replaces the restored redundant copy. */
	wp = rtp_packet(SSRC, AUDIO_PT, 11, 1160, false, p, sizeof(p));
	TASK_CHECK(wp && 0 == put_wire(jb, wp, now + 2 * SLOT_US));
	mem_deref(wp);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 10, 1000, true, false, "A0", 2));
	mem_deref(f.mb);

	/* The primary content wins over the redundant copy. */
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 11, 1160, false, false, "P11", 3));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_first_copy_wins(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t anchor[] = {'A'};
	static const uint8_t ra[] = {'R', 'a'};
	static const uint8_t rb[] = {'R', 'b'};
	static const uint8_t p12[] = {'1', '2'};
	static const uint8_t p13[] = {'1', '3'};
	struct wblock b12[2] = {
		{AUDIO_PT, 160, ra, sizeof(ra)},   /* slot 11, generation 1 */
		{AUDIO_PT, 0,   p12, sizeof(p12)},
	};
	struct wblock b13[2] = {
		{AUDIO_PT, 320, rb, sizeof(rb)},   /* slot 11, generation 2 */
		{AUDIO_PT, 0,   p13, sizeof(p13)},
	};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	w = red_packet(12, 1320, false, b12, 2);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	w = red_packet(13, 1480, false, b13, 2);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + 2 * SLOT_US));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	mem_deref(f.mb);

	/* First accepted redundant copy of slot 11 wins. */
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 11, 1160, false, true, "Ra", 2));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_played_primary_timeout(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	static const uint8_t late[] = {'L'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	mem_deref(f.mb);

	/* Slot 10 has already been played. */
	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, false, late, 1);
	TASK_CHECK(w && ETIMEDOUT == put_wire(jb, w, now + DELAY_US));
	mem_deref(w);

	mem_deref(jb);
	return 0;
}


static int test_duplicate_primary(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	static const uint8_t a2[] = {'B'};
	struct mbuf *w;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a2, 1);
	TASK_CHECK(w && EALREADY == put_wire(jb, w, now + 1));
	mem_deref(w);

	/* The window still accepts every remaining in-window slot. */
	w = rtp_packet(SSRC, AUDIO_PT, 11, 1160, false, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + 2));
	mem_deref(w);

	mem_deref(jb);
	return 0;
}


static int test_bad_last_block_atomic(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t anchor[] = {'A'};
	static const uint8_t r[] = {'R', '1', '1'};
	struct mbuf *w, *redmb;
	struct rtp_header hdr;
	struct jbuf_frame f;
	uint8_t h[4];
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	/* RED seq 12: valid redundant block for 11, but the primary ends up
	   empty because the redundant payload consumes every byte. */
	redmb = mbuf_alloc(32);
	TASK_CHECK(redmb != NULL);
	h[0] = 0x80 | AUDIO_PT;
	h[1] = (160 >> 6) & 0xff;
	h[2] = (uint8_t)(((160 & 0x3f) << 2) | (sizeof(r) >> 8));
	h[3] = (uint8_t)(sizeof(r) & 0xff);
	TASK_CHECK(0 == mbuf_write_mem(redmb, h, 4));
	TASK_CHECK(0 == mbuf_write_u8(redmb, AUDIO_PT));
	TASK_CHECK(0 == mbuf_write_mem(redmb, r, sizeof(r)));
	redmb->pos = 0;

	w = rtp_packet(SSRC, RED_PT, 12, 1320, false,
		       mbuf_buf(redmb), mbuf_get_left(redmb));
	mem_deref(redmb);
	TASK_CHECK(w != NULL);
	memset(&hdr, 0, sizeof(hdr));
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, w));
	TASK_CHECK(EBADMSG == jbuf_put_red(jb, &hdr, w, now + SLOT_US));
	mem_deref(w);

	/* Slot 10 (the anchor) still plays normally. */
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 10, 1000, true, false, "A", 1));
	mem_deref(f.mb);

	/* Slot 11 must not contain the earlier redundant copy. */
	memset(&f, 0, sizeof(f));
	f.mb = (struct mbuf *)(void *)1;
	TASK_CHECK(ENODATA ==
		   jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(f.mb == (struct mbuf *)(void *)1);

	mem_deref(jb);
	return 0;
}


static int test_mode_misuse(void)
{
	struct jbuf *red = NULL, *legacy = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	struct rtp_header hdr;
	struct mbuf *w, *mb;
	struct jbuf_frame f;
	void *mem = NULL;

	TASK_CHECK(0 == jbuf_alloc_red(&red, &c));
	TASK_CHECK(0 == jbuf_alloc(&legacy, 0, 8));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w != NULL);
	memset(&hdr, 0, sizeof(hdr));
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, w));
	mb = w;

	/* RED interfaces reject a legacy jitter buffer. */
	TASK_CHECK(EINVAL == jbuf_put_red(legacy, &hdr, mb, 1));
	TASK_CHECK(EINVAL == jbuf_get_red(legacy, 1, &f));

	/* Legacy interfaces reject a RED jitter buffer. */
	TASK_CHECK(EINVAL == jbuf_put(red, &hdr, mb));
	TASK_CHECK(EINVAL == jbuf_get(red, &hdr, &mem));

	mem_deref(w);
	mem_deref(red);
	mem_deref(legacy);
	return 0;
}


/* ------------------------------------------------------------------ */
/* playout group                                                       */
/* ------------------------------------------------------------------ */

static int test_anchor_eagain_and_marker(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A', 'A'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, sizeof(a));
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	/* Not due yet: EAGAIN and the output frame is left untouched. */
	memset(&f, 0, sizeof(f));
	f.mb = (struct mbuf *)(void *)1;
	f.redundant = true;
	TASK_CHECK(EAGAIN == jbuf_get_red(jb, now + DELAY_US - 1, &f));
	TASK_CHECK(f.mb == (struct mbuf *)(void *)1 && f.redundant == true);

	/* Due: one audio block, marker and PT preserved. */
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 10, 1000, true, false, "AA", 2));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_missing_slot_and_front_edge(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;
	unsigned i;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	mem_deref(f.mb);

	/* Slots 11..17 are empty but due: ENODATA, advancing each time. */
	for (i = 1; i < WINDOW; ++i) {
		memset(&f, 0, sizeof(f));
		f.mb = (struct mbuf *)(void *)1;
		TASK_CHECK(ENODATA ==
			   jbuf_get_red(jb, now + DELAY_US + i * SLOT_US, &f));
		TASK_CHECK(f.mb == (struct mbuf *)(void *)1);
	}

	/* Slot 18 is a full window past the only primary (seq 10). */
	memset(&f, 0, sizeof(f));
	f.mb = (struct mbuf *)(void *)1;
	TASK_CHECK(ENOENT ==
		   jbuf_get_red(jb, now + DELAY_US + WINDOW * SLOT_US, &f));
	TASK_CHECK(f.mb == (struct mbuf *)(void *)1);

	mem_deref(jb);
	return 0;
}


static int test_redundant_recovery(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t anchor[] = {'A'};
	static const uint8_t r11[] = {'R', '1', '1'};
	static const uint8_t r10[] = {'R', '1', '0'};
	static const uint8_t p12[] = {'P', '1', '2'};
	struct wblock bv[3] = {
		{AUDIO_PT, 320, r10, sizeof(r10)},
		{AUDIO_PT, 160, r11, sizeof(r11)},
		{AUDIO_PT, 0,   p12, sizeof(p12)},
	};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	/* Slot 11 was never sent as a primary; RED restores it. */
	w = red_packet(12, 1320, true, bv, 3);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 10, 1000, true, false, "A", 1));
	mem_deref(f.mb);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 11, 1160, false, true, "R11", 3));
	TASK_CHECK(f.hdr.m == 0);
	mem_deref(f.mb);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + 2 * SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 12, 1320, true, false, "P12", 3));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_out_of_order_double_wrap(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;
	const uint16_t seqv[4] = {65534, 65535, 0, 1};
	const uint32_t tsv[4]  = {0xFFFFFF00u, 0xFFFFFFA0u, 0x40u, 0xE0u};
	int order[3] = {3, 1, 2};   /* deliver seq 1, 65535, 0 late/o-o-o */
	unsigned i;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	/* Anchor first. */
	w = rtp_packet(SSRC, AUDIO_PT, seqv[0], tsv[0], true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	for (i = 0; i < 3; ++i) {
		unsigned j = (unsigned)order[i];

		w = rtp_packet(SSRC, AUDIO_PT, seqv[j], tsv[j], false, a, 1);
		TASK_CHECK(w && 0 == put_wire(jb, w, now + j * SLOT_US));
		mem_deref(w);
	}

	for (i = 0; i < 4; ++i) {
		memset(&f, 0, sizeof(f));
		TASK_CHECK(0 ==
			   jbuf_get_red(jb, now + DELAY_US + i * SLOT_US, &f));
		TASK_CHECK(f.hdr.seq == seqv[i]);
		TASK_CHECK(f.hdr.ts == tsv[i]);
		mem_deref(f.mb);
	}

	mem_deref(jb);
	return 0;
}


static int test_capacity_reject_recover(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(4, DEPTH);
	static const uint8_t a[] = {'A'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;
	uint16_t seq;
	unsigned i;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	/* Fill every window slot (seqs 10..13). */
	for (i = 0; i < 4; ++i) {
		seq = (uint16_t)(10 + i);
		w = rtp_packet(SSRC, AUDIO_PT, seq, 1000 + i * PTIME,
			       i == 0, a, 1);
		TASK_CHECK(w && 0 == put_wire(jb, w, now + i * SLOT_US));
		mem_deref(w);
	}

	/* Seq 14 is outside the window: rejected, state unchanged. */
	w = rtp_packet(SSRC, AUDIO_PT, 14, 1000 + 4 * PTIME, false, a, 1);
	TASK_CHECK(w && ERANGE == put_wire(jb, w, now + 4 * SLOT_US));
	mem_deref(w);

	/* Play out all four slots, freeing the logical window. */
	for (i = 0; i < 4; ++i) {
		memset(&f, 0, sizeof(f));
		TASK_CHECK(0 ==
			   jbuf_get_red(jb, now + DELAY_US + i * SLOT_US, &f));
		TASK_CHECK(f.hdr.seq == (uint16_t)(10 + i));
		mem_deref(f.mb);
	}

	/* The previously rejected slot is now accepted. */
	w = rtp_packet(SSRC, AUDIO_PT, 14, 1000 + 4 * PTIME, false, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + 4 * SLOT_US));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 ==
		   jbuf_get_red(jb, now + DELAY_US + 4 * SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 14, 1000 + 4 * PTIME, false, false, "A", 1));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_flush_new_anchor(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t a[] = {'A'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	mem_deref(f.mb);

	jbuf_flush(jb);

	/* A fresh packet establishes a brand new anchor. */
	w = rtp_packet(SSRC, AUDIO_PT, 50, 5000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + 10 * SLOT_US));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 ==
		   jbuf_get_red(jb, now + 10 * SLOT_US + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 50, 5000, true, false, "A", 1));
	mem_deref(f.mb);

	/* The old timeline is gone: seq 11 is behind the new anchor. */
	w = rtp_packet(SSRC, AUDIO_PT, 11, 1160, false, a, 1);
	TASK_CHECK(w && ETIMEDOUT ==
		   put_wire(jb, w, now + 11 * SLOT_US));
	mem_deref(w);

	mem_deref(jb);
	return 0;
}


static int test_rtp_roundtrip_and_legacy(void)
{
	/* RED path driven entirely through rtp_hdr_encode/decode. */
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	struct jbuf *legacy = NULL;
	static const uint8_t a0[] = {'A', '0'};
	static const uint8_t r31[] = {'R', '3', '1'};
	static const uint8_t p32[] = {'P', '3', '2'};
	struct wblock bv[2] = {
		{AUDIO_PT, 160, r31, sizeof(r31)},
		{AUDIO_PT, 0,   p32, sizeof(p32)},
	};
	struct mbuf *wire;
	struct rtp_header hdr, outh;
	struct jbuf_frame f;
	void *mem = NULL;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	/* Anchor: plain primary seq 30. */
	wire = rtp_packet(SSRC, AUDIO_PT, 30, 3000, true, a0, sizeof(a0));
	TASK_CHECK(wire != NULL);
	memset(&hdr, 0, sizeof(hdr));
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, wire));
	TASK_CHECK(hdr.seq == 30 && hdr.ts == 3000 && hdr.pt == AUDIO_PT);
	TASK_CHECK(0 == jbuf_put_red(jb, &hdr, wire, now));
	mem_deref(wire);

	/* RED seq 32 restores the missing slot 31. */
	wire = red_packet(32, 3320, false, bv, 2);
	TASK_CHECK(wire != NULL);
	memset(&hdr, 0, sizeof(hdr));
	TASK_CHECK(0 == rtp_hdr_decode(&hdr, wire));
	TASK_CHECK(hdr.seq == 32 && hdr.ts == 3320 && hdr.pt == RED_PT);
	TASK_CHECK(0 == jbuf_put_red(jb, &hdr, wire, now + 2 * SLOT_US));
	mem_deref(wire);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(0 == memcmp(mbuf_buf(f.mb), a0, sizeof(a0)));
	TASK_CHECK(f.redundant == false && f.hdr.seq == 30);
	mem_deref(f.mb);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(0 == memcmp(mbuf_buf(f.mb), r31, sizeof(r31)));
	TASK_CHECK(f.redundant == true && f.hdr.seq == 31);
	mem_deref(f.mb);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + 2 * SLOT_US, &f));
	TASK_CHECK(0 == memcmp(mbuf_buf(f.mb), p32, sizeof(p32)));
	TASK_CHECK(f.redundant == false && f.hdr.seq == 32);
	mem_deref(f.mb);
	mem_deref(jb);

	/* Legacy jbuf API keeps its original behaviour. */
	{
		struct mbuf *audio = mbuf_alloc(4);
		struct mbuf *w2;

		TASK_CHECK(0 == jbuf_alloc(&legacy, 0, 8));
		TASK_CHECK(audio && 0 == mbuf_write_mem(audio,
					(const uint8_t *)"abc", 3));
		audio->pos = 0;

		memset(&hdr, 0, sizeof(hdr));
		hdr.ver = 2; hdr.pt = AUDIO_PT; hdr.seq = 65535;
		hdr.ts = 0xffffff00; hdr.ssrc = SSRC;
		TASK_CHECK(0 == jbuf_put(legacy, &hdr, audio));
		hdr.seq = 1; hdr.ts += PTIME * 2;
		TASK_CHECK(0 == jbuf_put(legacy, &hdr, audio));

		TASK_CHECK(0 == jbuf_get(legacy, &outh, &mem));
		TASK_CHECK(outh.seq == 65535);
		w2 = mem;
		TASK_CHECK(mbuf_get_left(w2) == 3);
		mem = mem_deref(mem);

		TASK_CHECK(0 == jbuf_get(legacy, &outh, &mem));
		TASK_CHECK(outh.seq == 1);
		mem = mem_deref(mem);

		TASK_CHECK(ENOENT == jbuf_get(legacy, &outh, &mem));
		mem_deref(audio);
		mem_deref(legacy);
	}

	return 0;
}


static int test_conf_validation(void)
{
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	struct jbuf *jb = NULL;

	c.rate = 0;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.ptime_ticks = 0;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.window = 0;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.window = 32768;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.red_pt = c.audio_pt;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.audio_pt = 128;
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.history_depth = WINDOW;   /* must be <= window - 1 */
	TASK_CHECK(EINVAL == jbuf_alloc_red(&jb, &c));
	c = std_conf(WINDOW, DEPTH);
	c.delay_us = UINT64_MAX;   /* would overflow the deadline term */
	TASK_CHECK(EOVERFLOW == jbuf_alloc_red(&jb, &c));

	/* window == 1 with depth 0 is legal. */
	c = std_conf(1, 0);
	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));
	mem_deref(jb);
	return 0;
}


static int test_bad_packets_atomic(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t anchor[] = {'A'};
	static const uint8_t good[] = {'G', 'G'};
	static const uint8_t r[] = {'R'};
	struct wblock bad_pt[2] = {
		{7,        160, r, sizeof(r)},   /* inner PT mismatch */
		{AUDIO_PT, 0,   good, sizeof(good)},
	};
	struct wblock bad_off[2] = {
		{AUDIO_PT, 100, r, sizeof(r)},   /* not a ptime multiple */
		{AUDIO_PT, 0,   good, sizeof(good)},
	};
	struct mbuf *w;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	/* Wrong SSRC. */
	w = rtp_packet(SSRC + 1, AUDIO_PT, 11, 1160, false, good, sizeof(good));
	TASK_CHECK(w && EINVAL == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	/* Unknown payload type. */
	w = rtp_packet(SSRC, 7, 11, 1160, false, good, sizeof(good));
	TASK_CHECK(w && EINVAL == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	/* Empty plain audio payload. */
	w = rtp_packet(SSRC, AUDIO_PT, 11, 1160, false, good, 0);
	TASK_CHECK(w && EBADMSG == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	/* RED block with the wrong inner payload type. */
	w = red_packet(12, 1320, false, bad_pt, 2);
	TASK_CHECK(w && EINVAL == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	/* RED block with an offset that is not a multiple of ptime. */
	w = red_packet(12, 1320, false, bad_off, 2);
	TASK_CHECK(w && EBADMSG == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	/* A good packet is still accepted after all the rejections. */
	w = rtp_packet(SSRC, AUDIO_PT, 11, 1160, false, good, sizeof(good));
	TASK_CHECK(w && 0 == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	mem_deref(jb);
	return 0;
}


static int test_duplicate_redundant_in_packet(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(WINDOW, DEPTH);
	static const uint8_t anchor[] = {'A'};
	static const uint8_t ra[] = {'R', 'a'};
	static const uint8_t rb[] = {'R', 'b'};
	static const uint8_t p12[] = {'P', '1', '2'};
	struct wblock bv[3] = {
		{AUDIO_PT, 160, ra, sizeof(ra)},  /* both target slot 11 */
		{AUDIO_PT, 160, rb, sizeof(rb)},
		{AUDIO_PT, 0,   p12, sizeof(p12)},
	};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, anchor, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	w = red_packet(12, 1320, false, bv, 3);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + SLOT_US));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	mem_deref(f.mb);

	/* First redundant copy wins and only one slot is occupied. */
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(frame_eq(&f, 11, 1160, false, true, "Ra", 2));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


static int test_window_one(void)
{
	struct jbuf *jb = NULL;
	struct jbuf_red_conf c = std_conf(1, 0);
	static const uint8_t a[] = {'A'};
	static const uint8_t b[] = {'B'};
	struct mbuf *w;
	struct jbuf_frame f;
	uint64_t now = 100000;

	TASK_CHECK(0 == jbuf_alloc_red(&jb, &c));

	w = rtp_packet(SSRC, AUDIO_PT, 10, 1000, true, a, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now));
	mem_deref(w);

	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 == jbuf_get_red(jb, now + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 10, 1000, true, false, "A", 1));
	mem_deref(f.mb);

	/* Next slot is a full window past the front edge immediately. */
	memset(&f, 0, sizeof(f));
	f.mb = (struct mbuf *)(void *)1;
	TASK_CHECK(ENOENT ==
		   jbuf_get_red(jb, now + DELAY_US + SLOT_US, &f));
	TASK_CHECK(f.mb == (struct mbuf *)(void *)1);

	/* After flush a new anchor is accepted again. */
	jbuf_flush(jb);
	w = rtp_packet(SSRC, AUDIO_PT, 20, 2000, true, b, 1);
	TASK_CHECK(w && 0 == put_wire(jb, w, now + 2 * SLOT_US));
	mem_deref(w);
	memset(&f, 0, sizeof(f));
	TASK_CHECK(0 ==
		   jbuf_get_red(jb, now + 2 * SLOT_US + DELAY_US, &f));
	TASK_CHECK(frame_eq(&f, 20, 2000, true, false, "B", 1));
	mem_deref(f.mb);

	mem_deref(jb);
	return 0;
}


const struct task_case task_cases[] = {
	/* red_wire */
	{"red_wire", "ranges",                 test_wire_ranges},
	{"red_wire", "primary_only",           test_wire_primary_only},
	{"red_wire", "truncated",              test_wire_truncated},
	{"red_wire", "bad_length_and_empty",   test_wire_bad_length_and_empty},
	{"red_wire", "depth",                  test_wire_depth},

	/* slot_precedence */
	{"slot_precedence", "late_primary_replaces", test_late_primary_replaces},
	{"slot_precedence", "first_copy_wins",       test_first_copy_wins},
	{"slot_precedence", "played_primary_timeout",test_played_primary_timeout},
	{"slot_precedence", "duplicate_primary",     test_duplicate_primary},
	{"slot_precedence", "bad_last_block_atomic", test_bad_last_block_atomic},
	{"slot_precedence", "mode_misuse",           test_mode_misuse},
	{"slot_precedence", "conf_validation",       test_conf_validation},
	{"slot_precedence", "bad_packets_atomic",    test_bad_packets_atomic},
	{"slot_precedence", "dup_redundant_in_pkt",  test_duplicate_redundant_in_packet},

	/* playout */
	{"playout", "anchor_eagain_marker",  test_anchor_eagain_and_marker},
	{"playout", "missing_slot_front",    test_missing_slot_and_front_edge},
	{"playout", "redundant_recovery",    test_redundant_recovery},
	{"playout", "out_of_order_wrap",     test_out_of_order_double_wrap},
	{"playout", "capacity_recover",      test_capacity_reject_recover},
	{"playout", "flush_new_anchor",      test_flush_new_anchor},
	{"playout", "window_one",            test_window_one},
	{"playout", "rtp_roundtrip_legacy",  test_rtp_roundtrip_and_legacy},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
