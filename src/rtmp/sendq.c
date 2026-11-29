/**
 * @file rtmp/sendq.c  Real Time Messaging Protocol (RTMP) -- Sender Queue
 *
 * Copyright (C) 2010 Creytiv.com
 *
 * Media messages are queued and drained one chunk at a time under sender
 * flow control. Protocol control messages (types 1-6) keep their own chunk
 * stream and may overtake media that is waiting for acknowledgement credit.
 */
#include <string.h>
#include <re_types.h>
#include <re_fmt.h>
#include <re_mem.h>
#include <re_mbuf.h>
#include <re_net.h>
#include <re_sa.h>
#include <re_list.h>
#include <re_tcp.h>
#include <re_rtmp.h>
#include "rtmp.h"


static void sendq_ent_destructor(void *data)
{
	struct rtmp_sendq_ent *ent = data;

	list_unlink(&ent->le);
	mem_deref(ent->mb);
}


/**
 * Queue one RTMP message. The payload is copied, so the caller may release
 * its buffer once this call returns successfully.
 *
 * @param conn            RTMP connection
 * @param format          First-chunk header format
 * @param chunk_id        Chunk stream id
 * @param timestamp       Timestamp
 * @param timestamp_delta Timestamp delta
 * @param type_id         Message type id
 * @param msg_stream_id   Message stream id
 * @param payload         Message payload
 * @param len             Payload length
 *
 * @return 0 if accepted, otherwise errorcode
 */
int rtmp_sendq_enqueue(struct rtmp_conn *conn, unsigned format,
		       uint32_t chunk_id, uint32_t timestamp,
		       uint32_t timestamp_delta, uint8_t type_id,
		       uint32_t msg_stream_id, const uint8_t *payload,
		       size_t len)
{
	struct rtmp_sendq_ent *ent;
	struct mbuf *mb;
	int err;

	if (!conn || !payload || !len)
		return EINVAL;

	mb = mbuf_alloc(len);
	if (!mb)
		return ENOMEM;

	err = mbuf_write_mem(mb, payload, len);
	if (err)
		goto out;

	ent = mem_zalloc(sizeof(*ent), sendq_ent_destructor);
	if (!ent) {
		err = ENOMEM;
		goto out;
	}

	rtmp_chunk_send_init(&ent->cs, format, chunk_id, timestamp,
			     timestamp_delta, type_id, msg_stream_id,
			     mb->buf, len, conn->send_chunk_size);

	/* ownership of the payload buffer moves to the queue entry */
	ent->mb = mb;
	mb = NULL;

	ent->control = (type_id >= RTMP_TYPE_SET_CHUNK_SIZE &&
			type_id <= RTMP_TYPE_SET_PEER_BANDWIDTH);

	list_append(&conn->sendq, &ent->le, ent);

 out:
	mem_deref(mb);

	return err;
}


static struct rtmp_sendq_ent *next_control(struct rtmp_conn *conn)
{
	struct le *le;

	for (le = conn->sendq.head; le; le = le->next) {
		struct rtmp_sendq_ent *ent = le->data;

		if (ent->control)
			return ent;
	}

	return NULL;
}


/**
 * Drain the sender queue.
 *
 * Media chunks stop at the effective peer bandwidth window; control chunks
 * are always emitted and may pass blocked media. Every emitted chunk is
 * accounted in the cumulative send position. The pump is re-entrancy safe:
 * a nested invocation (e.g. a control message sent from inside a receive
 * callback) returns immediately while the outer drain keeps running.
 *
 * @param conn RTMP connection
 *
 * @return 0 if success, otherwise the first TCP error encountered
 */
int rtmp_conn_pump(struct rtmp_conn *conn)
{
	int err = 0;

	if (!conn || conn->pump_active)
		return 0;

	conn->pump_active = true;

	while (conn->sendq.head) {

		struct rtmp_sendq_ent *ent = conn->sendq.head->data;
		struct rtmp_sendq_ent *ctl;

		/*
		 * The FIFO head is blocked on flow credit. Control messages
		 * further back in the queue may overtake it; otherwise the
		 * queue waits for an acknowledgement or a larger window.
		 */
		if (!ent->control && rtmp_flow_blocked(&conn->flow)) {

			ctl = next_control(conn);
			if (!ctl)
				break;

			ent = ctl;
		}

		err = rtmp_chunk_send_step(&ent->cs, conn->tc);
		if (err)
			break;

		rtmp_flow_account_sent(&conn->flow, ent->cs.last_wire);

		if (rtmp_chunk_send_done(&ent->cs))
			mem_deref(ent);
	}

	conn->pump_active = false;

	return err;
}
