/**
 * @file jbuf_red.c  RFC 2198 RED aware jitter buffer
 *
 * Copyright (C) 2010 Creytiv.com
 */
#include <string.h>
#include "jbuf.h"


#define DEBUG_MODULE "jbuf-red"
#define DEBUG_LEVEL 5
#include <re_dbg.h>


/** Signed 16 bit sequence number distance */
static inline int16_t seq_diff(uint16_t a, uint16_t b)
{
	return (int16_t)(a - b);
}


/** Signed 32 bit timestamp distance */
static inline int32_t ts_diff(uint32_t a, uint32_t b)
{
	return (int32_t)(a - b);
}


static inline bool seq_before(uint16_t a, uint16_t b)
{
	return seq_diff(a, b) < 0;
}


/** Current playout front as a signed distance from the anchor */
static inline int32_t play_offset(const struct jbuf *jb)
{
	return (int32_t)jb->play_k;
}


/** Saturating addition, so a deadline calculation can never wrap */
static inline uint64_t sat_add64(uint64_t a, uint64_t b)
{
	return (a > UINT64_MAX - b) ? UINT64_MAX : a + b;
}


/**
 * Playout deadline of slot k:
 *
 *   due(k) = A + delay_us + floor(k * ptime_ticks * 1000000 / rate)
 *
 * Saturates to UINT64_MAX if the intermediate product cannot be held in
 * 64 bits; such a slot can never become due for a real monotonic clock.
 */
static uint64_t slot_due(const struct jbuf *jb, uint32_t k)
{
	const struct jbuf_red_conf *c = &jb->conf;
	uint64_t ticks_us = (uint64_t)c->ptime_ticks * 1000000ULL;
	uint64_t term;

	if (k && ticks_us > UINT64_MAX / k)
		term = UINT64_MAX;
	else
		term = (ticks_us * k) / c->rate;

	return sat_add64(sat_add64(jb->anchor_arrival, c->delay_us), term);
}


static struct jbuf_slot *slot_at(struct jbuf *jb, uint32_t k)
{
	return &jb->slot[k % jb->conf.window];
}


/** Allocate an independent mbuf holding one payload range */
static struct mbuf *dup_range(const struct mbuf *src, size_t start,
			      size_t len)
{
	struct mbuf *dst = mbuf_alloc(len ? len : 1);
	int err;

	if (!dst)
		return NULL;

	err = mbuf_write_mem(dst, src->buf + start, len);
	if (err) {
		mem_deref(dst);
		return NULL;
	}

	dst->pos = 0;
	return dst;
}


static void synth_hdr(const struct jbuf *jb, struct rtp_header *out,
		      uint16_t seq, uint32_t ts, bool marker)
{
	memset(out, 0, sizeof(*out));
	out->ver  = RTP_VERSION;
	out->pt   = jb->conf.audio_pt;
	out->seq  = seq;
	out->ts   = ts;
	out->ssrc = jb->conf.ssrc;
	out->m    = marker;
}


/**
 * Allocate a RED aware jitter buffer
 *
 * @param jbp  Pointer to returned jitter buffer
 * @param conf Timeline and payload configuration
 *
 * @return 0 if success, otherwise errorcode
 */
int jbuf_alloc_red(struct jbuf **jbp, const struct jbuf_red_conf *conf)
{
	struct jbuf *jb;
	uint64_t per_slot, term_max;

	if (!jbp || !conf)
		return EINVAL;

	if (!conf->rate || !conf->ptime_ticks)
		return EINVAL;

	if (conf->window == 0 || conf->window >= 32768)
		return EINVAL;

	if (conf->audio_pt > 127 || conf->red_pt > 127)
		return EINVAL;

	if (conf->audio_pt == conf->red_pt)
		return EINVAL;

	if (conf->history_depth > conf->window - 1)
		return EINVAL;

	/* Prove that every in-window deadline fits in 64 bits. */
	per_slot = (uint64_t)conf->ptime_ticks * 1000000ULL / conf->rate;
	if (conf->window > 1) {
		if (per_slot &&
		    per_slot > UINT64_MAX / (conf->window - 1))
			return EOVERFLOW;

		term_max = per_slot * (conf->window - 1);
		if (term_max > UINT64_MAX - conf->delay_us)
			return EOVERFLOW;
	}

	jb = mem_zalloc(sizeof(*jb), jbuf_destructor);
	if (!jb)
		return ENOMEM;

	list_init(&jb->pooll);
	list_init(&jb->framel);

	jb->red  = true;
	jb->conf = *conf;

	jb->slot = mem_zalloc(sizeof(jb->slot[0]) * conf->window, NULL);
	if (!jb->slot) {
		mem_deref(jb);
		return ENOMEM;
	}

	*jbp = jb;
	return 0;
}


/** One validated block ready to be committed to a slot */
struct pending {
	uint32_t k;        /**< Slot offset from the anchor              */
	bool primary;      /**< Primary versus redundant block           */
	bool ignore;       /**< Redundant block silently dropped         */
	bool fill;         /**< Target slot must be written              */
	struct mbuf *mb;   /**< Owned payload copy, NULL when ignored    */
	struct rtp_header hdr;
};


static void pending_clear(struct pending *pv, size_t n)
{
	size_t i;

	if (!pv)
		return;

	for (i = 0; i < n; ++i)
		pv[i].mb = mem_deref(pv[i].mb);
}


/**
 * Validate the primary block against the fixed-step timeline.
 *
 * @param jb  Jitter buffer
 * @param hdr RTP header of the incoming packet
 * @param kp  Returned slot offset from the anchor
 *
 * @return 0 if accepted, ETIMEDOUT if already played, ERANGE if outside
 *         the window, EBADMSG on a timeline mismatch
 */
static int check_primary(struct jbuf *jb, const struct rtp_header *hdr,
			 uint32_t *kp)
{
	int32_t d, play;
	int64_t expect_ts;

	if (!jb->anchored) {
		*kp = 0;
		return 0;
	}

	d    = seq_diff(hdr->seq, jb->anchor_seq);
	play = play_offset(jb);

	if (d < play)
		return ETIMEDOUT;

	if ((uint32_t)(d - play) >= jb->conf.window)
		return ERANGE;

	expect_ts = (int64_t)d * jb->conf.ptime_ticks;
	if (expect_ts < INT32_MIN || expect_ts > INT32_MAX)
		return EBADMSG;

	if (ts_diff(hdr->ts, jb->anchor_ts) != (int32_t)expect_ts)
		return EBADMSG;

	*kp = (uint32_t)d;
	return 0;
}


/**
 * Put one RTP packet (plain audio or RFC 2198 RED) into the jitter buffer.
 *
 * Every block and the ring capacity is validated before any slot, the
 * anchor or the primary front edge is modified.
 *
 * @param jb     Jitter buffer
 * @param hdr    RTP header
 * @param mb     Buffer positioned at the packet payload
 * @param now_us Monotonic arrival time in [us]
 *
 * @return 0 if success, otherwise errorcode; state is untouched on error
 */
int jbuf_put_red(struct jbuf *jb, const struct rtp_header *hdr,
		 struct mbuf *mb, uint64_t now_us)
{
	struct red_msg red;
	const struct red_block *rv;
	struct pending *pv = NULL;
	size_t n, i;
	bool is_red;
	uint32_t need = 0, primary_k = 0;
	int err = 0;

	if (!jb || !hdr || !mb)
		return EINVAL;

	if (!jb->red)
		return EINVAL;

	if (hdr->ssrc != jb->conf.ssrc)
		return EINVAL;

	if (hdr->pt == jb->conf.red_pt)
		is_red = true;
	else if (hdr->pt == jb->conf.audio_pt)
		is_red = false;
	else
		return EINVAL;

	memset(&red, 0, sizeof(red));

	if (is_red) {
		err = red_msg_decode(&red, mb, jb->conf.history_depth);
		if (err)
			return err;

		rv = red.blockv;
		n  = red.count;
	}
	else {
		rv = NULL;
		n  = 1;

		if (0 == mbuf_get_left(mb)) {
			err = EBADMSG;
			goto out;
		}
	}

	pv = mem_zalloc(sizeof(pv[0]) * n, NULL);
	if (!pv) {
		err = ENOMEM;
		goto out;
	}

	/* Primary block validation, common to RED and plain packets. */
	err = check_primary(jb, hdr, &primary_k);
	if (err)
		goto out;

	pv[n - 1].primary = true;
	pv[n - 1].k       = primary_k;

	for (i = 0; i < n; ++i) {
		size_t start, len;
		uint32_t k;

		if (is_red) {
			if (rv[i].pt != jb->conf.audio_pt) {
				err = EINVAL;
				goto out;
			}
			start = rv[i].start;
			len   = rv[i].len;
		}
		else {
			start = mb->pos;
			len   = mbuf_get_left(mb);
		}

		if (i == n - 1) {
			struct jbuf_slot *s;

			k = primary_k;
			pv[i].k = k;

			if (jb->anchored) {
				s = slot_at(jb, k);
				if (s->used && s->primary) {
					/* Duplicate primary: first one wins. */
					err = EALREADY;
					goto out;
				}
				pv[i].fill = !s->used;
			}
			else {
				pv[i].fill = true;
			}

			pv[i].mb = dup_range(mb, start, len);
			if (!pv[i].mb) {
				err = ENOMEM;
				goto out;
			}

			synth_hdr(jb, &pv[i].hdr, hdr->seq, hdr->ts, hdr->m);
			continue;
		}

		/* Redundant block. */
		{
			uint32_t gen;
			int32_t rd, play;
			struct jbuf_slot *s;

			pv[i].primary = false;
			pv[i].ignore  = true;

			if (rv[i].ts_offset == 0 ||
			    rv[i].ts_offset % jb->conf.ptime_ticks != 0) {
				err = EBADMSG;
				goto out;
			}

			gen = rv[i].ts_offset / jb->conf.ptime_ticks;
			if (gen == 0 || gen > jb->conf.history_depth) {
				err = EOVERFLOW;
				goto out;
			}

			/* Before the anchor the block is older than the
			   first playout slot: silently ignore. */
			if (!jb->anchored)
				continue;

			rd   = seq_diff(hdr->seq, jb->anchor_seq) -
			       (int32_t)gen;
			play = play_offset(jb);

			if (rd < play)
				continue; /* at or behind playout front */

			if ((uint32_t)(rd - play) >= jb->conf.window)
				continue; /* outside the window */

			k = (uint32_t)rd;
			s = slot_at(jb, k);
			if (s->used)
				continue; /* same level: first copy wins */

			/* Another block in this same packet already targets
			   this slot: keep the first accepted copy. */
			{
				size_t j;

				for (j = 0; j < i; ++j) {
					if (!pv[j].ignore && pv[j].fill &&
					    pv[j].k == k)
						break;
				}
				if (j < i)
					continue;
			}

			pv[i].ignore = false;
			pv[i].fill   = true;
			pv[i].k      = k;
			pv[i].mb     = dup_range(mb, start, len);
			if (!pv[i].mb) {
				err = ENOMEM;
				goto out;
			}

			synth_hdr(jb, &pv[i].hdr,
				  hdr->seq - (uint16_t)gen,
				  hdr->ts - rv[i].ts_offset, false);
		}
	}

	for (i = 0; i < n; ++i) {
		if (pv[i].fill)
			++need;
	}

	if (jb->nused + need > jb->conf.window) {
		err = ENOMEM;
		goto out;
	}

	/* All checks passed: commit in one step. */
	if (!jb->anchored) {
		jb->anchored       = true;
		jb->anchor_seq     = hdr->seq;
		jb->anchor_ts      = hdr->ts;
		jb->anchor_arrival = now_us;
		jb->play_k         = 0;
		jb->front          = hdr->seq;
		jb->front_valid    = true;
	}
	else if (!jb->front_valid || seq_before(jb->front, hdr->seq)) {
		jb->front = hdr->seq;
	}

	for (i = 0; i < n; ++i) {
		struct jbuf_slot *s;

		if (pv[i].ignore)
			continue;

		/* Redundant blocks only fill slots observed empty during
		   validation; the primary always commits (a duplicate
		   primary was rejected earlier). */
		if (!pv[i].primary && !pv[i].fill)
			continue;

		s = slot_at(jb, pv[i].k);

		if (s->used) {
			/* Late primary replaces a restored redundant copy;
			   the slot itself is already counted. */
			if (pv[i].primary && !s->primary)
				s->mb = mem_deref(s->mb);
			else
				continue;
		}
		else {
			++jb->nused;
		}

		s->mb      = pv[i].mb;
		pv[i].mb   = NULL;
		s->hdr     = pv[i].hdr;
		s->primary = pv[i].primary;
		s->used    = true;
	}

out:
	pending_clear(pv, n);
	mem_deref(pv);
	red_msg_deinit(&red);
	return err;
}


/**
 * Get the current playout slot
 *
 * @param jb    Jitter buffer
 * @param now_us Monotonic time in [us]
 * @param frame Returned slot frame; ownership of frame->mb is transferred
 *
 * @return 0 with one audio block, EAGAIN if not due, ENOENT if the slot
 *         is beyond the primary front edge, ENODATA if due but empty
 */
int jbuf_get_red(struct jbuf *jb, uint64_t now_us, struct jbuf_frame *frame)
{
	struct jbuf_slot *s;
	uint16_t cur_seq;
	uint64_t due;
	int16_t front_diff;
	int ret = ENODATA;

	if (!jb || !frame)
		return EINVAL;

	if (!jb->red)
		return EINVAL;

	if (!jb->anchored || !jb->front_valid)
		return ENOENT;

	cur_seq = jb->anchor_seq + (uint16_t)jb->play_k;

	due = slot_due(jb, jb->play_k);
	if (now_us < due)
		return EAGAIN;

	/* A slot at or further than one window behind the highest primary
	   front edge is outside the buffering range: report it, do not
	   advance. A negative difference means the front edge is ahead of
	   the current slot, which is the normal case. */
	front_diff = seq_diff(cur_seq, jb->front);
	if (front_diff >= (int16_t)jb->conf.window)
		return ENOENT;

	s = slot_at(jb, jb->play_k);

	if (s->used) {
		frame->hdr       = s->hdr;
		frame->mb        = s->mb;
		frame->redundant = !s->primary;

		s->mb   = NULL;
		s->used = false;
		--jb->nused;
		ret = 0;
	}

	++jb->play_k;

	return ret;
}


/**
 * Flush all RED slots and reset the anchor; configuration is retained.
 *
 * @param jb Jitter buffer
 */
void jbuf_red_flush(struct jbuf *jb)
{
	uint32_t i;

	if (!jb || !jb->red)
		return;

	for (i = 0; i < jb->conf.window; ++i) {
		jb->slot[i].mb = mem_deref(jb->slot[i].mb);
		jb->slot[i].used = false;
	}

	jb->nused       = 0;
	jb->anchored    = false;
	jb->front_valid = false;
	jb->play_k      = 0;
}
