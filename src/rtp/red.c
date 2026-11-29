/**
 * @file red.c  RFC 2198 RTP Redundant Audio Data (RED)
 *
 * Copyright (C) 2010 Creytiv.com
 */
#include <re_types.h>
#include <re_fmt.h>
#include <re_mem.h>
#include <re_mbuf.h>
#include <re_rtp.h>


#define DEBUG_MODULE "red"
#define DEBUG_LEVEL 5
#include <re_dbg.h>


/**
 * Decode an RFC 2198 RED payload
 *
 * The mbuf position is taken as the start of the RED payload and is left
 * untouched; block payload ranges are reported as absolute mbuf positions.
 * Redundant blocks use the 4-byte header chain, the primary block uses a
 * single-byte header, and payloads follow the complete header chain in the
 * same order. The whole message, including the remaining primary payload,
 * must be present in the mbuf.
 *
 * @param msg       Decoded RED message, initialised by the caller; release
 *                  with red_msg_deinit()
 * @param mb        Buffer positioned at the RED payload
 * @param max_depth Maximum accepted number of redundant (history) blocks
 *
 * @return 0 if success, EBADMSG for a malformed packet, EINVAL for bad
 *         arguments or EOVERFLOW when the history depth is exceeded
 */
int red_msg_decode(struct red_msg *msg, struct mbuf *mb, uint16_t max_depth)
{
	const size_t base = mb ? mb->pos : 0;
	size_t left, hdr_end, payload_pos, total_payload = 0;
	size_t i, n = 0, cap;
	bool primary = false;

	if (!msg || !mb)
		return EINVAL;

	msg->blockv = NULL;
	msg->count  = 0;

	left = mbuf_get_left(mb);
	if (left < 1)
		return EBADMSG;

	/* At most (left+3)/4 headers can fit in the available bytes. */
	cap = (left + 3) / 4;
	msg->blockv = mem_zalloc(sizeof(msg->blockv[0]) * cap, NULL);
	if (!msg->blockv)
		return ENOMEM;

	/* Parse the header chain: redundant 4-byte headers followed by
	   the single-byte primary header. */
	while (left >= 1) {
		const size_t hp = base + n * 4;
		const uint8_t b0 = mb->buf[hp];

		if (b0 & 0x80) {
			uint16_t ts_off;
			size_t blen;

			if (left < 4)
				goto badmsg;

			ts_off = ((uint16_t)(mb->buf[hp + 1]) << 6)
				| (mb->buf[hp + 2] >> 2);
			blen   = ((size_t)(mb->buf[hp + 2] & 0x03) << 8)
				| mb->buf[hp + 3];

			if (n >= cap)
				goto badmsg;

			/* Reject empty audio blocks early. */
			if (0 == blen)
				goto badmsg;

			msg->blockv[n].pt        = b0 & 0x7f;
			msg->blockv[n].ts_offset = ts_off;
			msg->blockv[n].len       = blen;
			++n;
			left -= 4;

			if (n > max_depth)
				goto overflow;
		}
		else {
			if (n >= cap)
				goto badmsg;

			msg->blockv[n].pt        = b0 & 0x7f;
			msg->blockv[n].ts_offset = 0;
			msg->blockv[n].len       = 0; /* primary: remainder */
			++n;
			primary = true;
			left   -= 1;
			break;
		}
	}

	if (!primary)
		goto badmsg;

	hdr_end = base + (n - 1) * 4 + 1;
	if (hdr_end > mb->end)
		goto badmsg;

	/* All redundant payloads have explicit lengths; the primary gets
	   whatever remains after them. */
	for (i = 0; i < n - 1; ++i)
		total_payload += msg->blockv[i].len;

	if (total_payload > mb->end - hdr_end)
		goto badmsg;

	if (mb->end - hdr_end - total_payload == 0)
		goto badmsg;

	msg->blockv[n - 1].len = mb->end - hdr_end - total_payload;

	payload_pos = hdr_end;
	for (i = 0; i < n; ++i) {
		msg->blockv[i].start = payload_pos;
		payload_pos += msg->blockv[i].len;
	}

	msg->count = n;

	return 0;

overflow:
	msg->blockv = mem_deref(msg->blockv);
	return EOVERFLOW;

badmsg:
	msg->blockv = mem_deref(msg->blockv);
	return EBADMSG;
}


/**
 * Release a decoded RED message
 *
 * @param msg Decoded RED message, may be NULL
 */
void red_msg_deinit(struct red_msg *msg)
{
	if (!msg)
		return;

	msg->blockv = mem_deref(msg->blockv);
	msg->count  = 0;
}
