/**
 * @file rtmp/chunk.c  Real Time Messaging Protocol (RTMP) -- Chunking
 *
 * Copyright (C) 2010 Creytiv.com
 */
#include <string.h>
#include <re_types.h>
#include <re_fmt.h>
#include <re_mem.h>
#include <re_mbuf.h>
#include <re_net.h>
#include <re_sa.h>
#include <re_tcp.h>
#include <re_list.h>
#include <re_rtmp.h>
#include "rtmp.h"


/**
 * Initialise a stepwise chunker for one RTMP message.
 *
 * The wire format is identical to the former stateless chunker: a type 0
 * (or requested format) header for the first chunk followed by type 3
 * continuation headers. The payload is borrowed and must stay valid until
 * the message has been fully emitted.
 *
 * @param cs              Chunk sender state
 * @param format          First-chunk header format
 * @param chunk_id        Chunk stream id
 * @param timestamp       Timestamp
 * @param timestamp_delta Timestamp delta
 * @param type_id         Message type id
 * @param msg_stream_id   Message stream id
 * @param payload         Message payload
 * @param len             Payload length
 * @param max_chunk_sz    Negotiated send chunk size
 */
void rtmp_chunk_send_init(struct rtmp_chunk_send *cs, unsigned format,
			  uint32_t chunk_id, uint32_t timestamp,
			  uint32_t timestamp_delta, uint8_t type_id,
			  uint32_t msg_stream_id, const uint8_t *payload,
			  size_t len, size_t max_chunk_sz)
{
	if (!cs)
		return;

	memset(cs, 0, sizeof(*cs));

	cs->payload = payload;
	cs->len     = len;
	cs->off     = 0;
	cs->chunk_sz = max_chunk_sz;
	cs->last_wire = 0;

	memset(&cs->hdr, 0, sizeof(cs->hdr));
	cs->hdr.format        = format;
	cs->hdr.chunk_id      = chunk_id;
	cs->hdr.timestamp     = timestamp;
	cs->hdr.timestamp_delta = timestamp_delta;
	cs->hdr.length        = (uint32_t)len;
	cs->hdr.type_id       = type_id;
	cs->hdr.stream_id     = msg_stream_id;
}


/**
 * Emit the next chunk of the message on the TCP connection.
 *
 * @param cs Chunk sender state
 * @param tc TCP connection
 *
 * @return 0 if success, otherwise errorcode
 */
int rtmp_chunk_send_step(struct rtmp_chunk_send *cs, struct tcp_conn *tc)
{
	struct mbuf *mb;
	size_t chunk_sz;
	int err;

	if (!cs || !tc || rtmp_chunk_send_done(cs))
		return EINVAL;

	chunk_sz = min(cs->len - cs->off, cs->chunk_sz);

	mb = mbuf_alloc(cs->chunk_sz + 32);
	if (!mb)
		return ENOMEM;

	err  = rtmp_header_encode(mb, &cs->hdr);
	err |= mbuf_write_mem(mb, cs->payload + cs->off, chunk_sz);
	if (err)
		goto out;

	mb->pos = 0;

	{
		const size_t wire_sz = mbuf_get_left(mb);

		err = tcp_send(tc, mb);
		if (err)
			goto out;

		cs->last_wire = wire_sz;
	}

	cs->off += chunk_sz;

	/* remaining chunks reuse the type 3 header */
	cs->hdr.format = 3;

 out:
	mem_deref(mb);

	return err;
}


/**
 * Check whether the whole message has been emitted
 *
 * @param cs Chunk sender state
 *
 * @return true when all payload bytes have been chunked
 */
bool rtmp_chunk_send_done(const struct rtmp_chunk_send *cs)
{
	return !cs || cs->off >= cs->len;
}
