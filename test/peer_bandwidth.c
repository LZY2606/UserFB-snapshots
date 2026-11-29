/**
 * @file peer_bandwidth.c  RTMP sender flow-control regression tests
 *
 * The cases drive the production sender through a real struct tcp_conn.
 * A TCP helper that handles outgoing buffers intercepts bytes below the
 * socket, so the whole rtmp_sendq / chunker / flow-control path runs with
 * deterministic wire capture and no dependence on kernel TCP buffering.
 * This is the same interception style as task_support/baseline.c; it keeps
 * the suite hermetic on platforms where local loopback bind is unavailable.
 *
 * Groups:
 *   limits - Set Peer Bandwidth hard/soft/dynamic rules and error handling
 *   credit - window exhaustion, ACK validation and control precedence
 *   wire   - on-the-wire bytes, manual headers and dechunker equivalence
 */
#include "src/rtmp/conn.c"
#include "task_support/check.h"
#include <re_main.h>
#include <stdio.h>
#include <string.h>


#define TEST_CHUNK_SIZE 128u
#define TEST_VIDEO_CSID 6u


struct harness {
	struct rtmp_conn conn;
	struct tcp_conn *tc;
	struct tcp_helper *helper;
	struct mbuf *wire;       /**< every byte handed to TCP, in order */
	size_t writes;
};


static bool harness_send(int *err, struct mbuf *mb, void *arg)
{
	struct harness *h = arg;

	if (mbuf_get_left(mb)) {
		int e = mbuf_write_mem(h->wire, mbuf_buf(mb),
				       mbuf_get_left(mb));
		if (e) {
			*err = e;
			return true;
		}
		++h->writes;
	}

	*err = 0;
	return true;   /* consume here; the socket is never touched */
}


static int harness_init(struct harness *h)
{
	struct sa peer;
	int err;

	memset(h, 0, sizeof(*h));

	list_init(&h->conn.streaml);
	list_init(&h->conn.ctransl);
	list_init(&h->conn.sendq);
	rtmp_flow_reset(&h->conn.flow);

	h->conn.state = RTMP_STATE_HANDSHAKE_DONE;
	h->conn.send_chunk_size = TEST_CHUNK_SIZE;
	h->conn.window_ack_size = WINDOW_ACK_SIZE;

	h->wire = mbuf_alloc(4096);
	if (!h->wire)
		return ENOMEM;

	sa_set_in(&peer, 0x7f000001, 9999);
	err = tcp_conn_alloc(&h->tc, &peer, NULL, NULL, NULL, NULL);
	if (err)
		goto out;

	err = tcp_register_helper(&h->helper, h->tc, 0, NULL,
				  harness_send, NULL, h);
	if (err)
		goto out;

	h->conn.tc = h->tc;
 out:
	if (err) {
		mem_deref(h->helper);
		mem_deref(h->tc);
		mem_deref(h->wire);
	}
	return err;
}


static void harness_exit(struct harness *h)
{
	list_flush(&h->conn.sendq);
	mem_deref(h->helper);
	mem_deref(h->tc);
	mem_deref(h->wire);
}


static int ensure_libre(void)
{
	static bool ready;
	int err = 0;

	if (!ready) {
		err = libre_init();
		if (!err)
			ready = true;
	}
	return err;
}


/* Build a Set Peer Bandwidth message payload (4 byte window + 1 limit) */
static struct mbuf *bw_payload(uint32_t window, uint8_t limit)
{
	struct mbuf *mb = mbuf_alloc(5);

	if (!mb)
		return NULL;

	mbuf_write_u32(mb, htonl(window));
	mbuf_write_u8(mb, limit);
	mb->pos = 0;
	return mb;
}


/* Deliver a control message straight to the production dispatcher */
static int dispatch_control(struct harness *h, uint8_t type,
			    struct mbuf *mb)
{
	struct rtmp_header hdr;

	memset(&hdr, 0, sizeof(hdr));
	hdr.type_id = type;
	hdr.chunk_id = RTMP_CHUNK_ID_CONTROL;
	hdr.stream_id = RTMP_CONTROL_STREAM_ID;

	return rtmp_dechunk_handler(&hdr, mb, &h->conn);
}


static int set_bandwidth(struct harness *h, uint32_t window, uint8_t limit)
{
	struct mbuf *mb = bw_payload(window, limit);
	int err;

	if (!mb)
		return ENOMEM;

	err = dispatch_control(h, RTMP_TYPE_SET_PEER_BANDWIDTH, mb);
	mem_deref(mb);
	return err;
}


static int send_ack(struct harness *h, uint32_t ack32)
{
	struct mbuf *mb = mbuf_alloc(4);
	int err;

	if (!mb)
		return ENOMEM;

	mbuf_write_u32(mb, htonl(ack32));
	mb->pos = 0;

	err = dispatch_control(h, RTMP_TYPE_ACKNOWLEDGEMENT, mb);
	mem_deref(mb);
	return err;
}


static void fill_payload(uint8_t *p, size_t len, uint8_t seed)
{
	size_t i;

	for (i = 0; i < len; i++)
		p[i] = (uint8_t)(seed + (uint8_t)i);
}


struct collector {
	int count;
	struct rtmp_header hdr;
	struct mbuf *payload;
};


static int collector_h(const struct rtmp_header *hdr, struct mbuf *mb,
		       void *arg)
{
	struct collector *c = arg;

	c->hdr = *hdr;
	mem_deref(c->payload);
	c->payload = mbuf_dup(mb);
	if (c->payload)
		c->payload->pos = 0;
	++c->count;
	return 0;
}


/* the production dechunker consumes one chunk per call */
static int feed_all(struct rtmp_dechunker *rd, struct mbuf *in)
{
	while (mbuf_get_left(in)) {
		int err = rtmp_dechunker_receive(rd, in);
		if (err)
			return err;
	}
	return 0;
}


/* ----------------------------------------------------------------------- */
/* limits group                                                            */
/* ----------------------------------------------------------------------- */

static int case_hard_soft_dynamic(void)
{
	struct harness h;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	/* no limit yet: media is unrestricted */
	TASK_CHECK(!h.conn.flow.limited);
	TASK_CHECK(!rtmp_flow_blocked(&h.conn.flow));

	/* hard replaces the window outright */
	err = set_bandwidth(&h, 1000, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.limited);
	TASK_CHECK(h.conn.flow.window == 1000);
	TASK_CHECK(h.conn.flow.limit_type == RTMP_BW_LIMIT_HARD);

	/* hard again, different value */
	err = set_bandwidth(&h, 2000, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 2000);

	/* soft takes the smaller window; a larger soft value leaves the
	 * hard window and the effective hard type in place */
	err = set_bandwidth(&h, 3000, RTMP_BW_LIMIT_SOFT);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 2000);
	TASK_CHECK(h.conn.flow.limit_type == RTMP_BW_LIMIT_HARD);

	err = set_bandwidth(&h, 1500, RTMP_BW_LIMIT_SOFT);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 1500);
	TASK_CHECK(h.conn.flow.limit_type == RTMP_BW_LIMIT_SOFT);

	/* dynamic is ignored while a soft limit is active */
	err = set_bandwidth(&h, 500, RTMP_BW_LIMIT_DYNAMIC);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 1500);

	/* back to hard, then dynamic behaves like hard */
	err = set_bandwidth(&h, 4000, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 4000);

	err = set_bandwidth(&h, 2500, RTMP_BW_LIMIT_DYNAMIC);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 2500);
	TASK_CHECK(h.conn.flow.limit_type == RTMP_BW_LIMIT_HARD);

	/* soft as the very first limit on a fresh connection takes the value */
	harness_exit(&h);
	err = harness_init(&h);
	TASK_CHECK(!err);
	err = set_bandwidth(&h, 777, RTMP_BW_LIMIT_SOFT);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.limited);
	TASK_CHECK(h.conn.flow.window == 777);

	harness_exit(&h);
	return 0;
}


static int case_invalid_unchanged(void)
{
	struct harness h;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	err = set_bandwidth(&h, 1234, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 1234);

	/* zero window: protocol error, state untouched */
	err = set_bandwidth(&h, 0, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(h.conn.flow.window == 1234);
	TASK_CHECK(h.conn.flow.limit_type == RTMP_BW_LIMIT_HARD);

	/* unknown limit type: protocol error, state untouched */
	err = set_bandwidth(&h, 4321, 99);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(h.conn.flow.window == 1234);

	/* the largest window below 2^31 is accepted */
	err = rtmp_flow_set_bandwidth(&h.conn.flow, 0x7fffffffu,
				      RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.window == 0x7fffffffu);

	/* window at 2^31 and above is outside the valid range */
	err = rtmp_flow_set_bandwidth(&h.conn.flow, 0x80000000u,
				      RTMP_BW_LIMIT_HARD);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(h.conn.flow.window == 0x7fffffffu);

	/* receive ACK threshold must not have moved */
	TASK_CHECK(h.conn.window_ack_size == WINDOW_ACK_SIZE);

	harness_exit(&h);
	return 0;
}


static int case_window_ack_independence(void)
{
	struct harness h;
	struct mbuf *mb;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	/* Window Acknowledgement Size only arms receive ACKs */
	mb = mbuf_alloc(4);
	TASK_CHECK(mb != NULL);
	mbuf_write_u32(mb, htonl(12345u));
	mb->pos = 0;
	err = dispatch_control(&h, RTMP_TYPE_WINDOW_ACK_SIZE, mb);
	mem_deref(mb);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.window_ack_size == 12345);
	TASK_CHECK(!h.conn.flow.limited);
	TASK_CHECK(h.conn.flow.sent == 0);

	/* Set Peer Bandwidth must not touch the receive threshold */
	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.window_ack_size == 12345);
	TASK_CHECK(h.conn.flow.limited);
	TASK_CHECK(h.conn.flow.window == 64);

	harness_exit(&h);
	return 0;
}


static int case_connection_isolation(void)
{
	struct harness a, b;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&a);
	TASK_CHECK(!err);
	err = harness_init(&b);
	TASK_CHECK(!err);

	err = set_bandwidth(&a, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);

	/* the second connection must not inherit the first one's window */
	TASK_CHECK(a.conn.flow.limited);
	TASK_CHECK(a.conn.flow.window == 64);
	TASK_CHECK(!b.conn.flow.limited);
	TASK_CHECK(b.conn.flow.window == 0);
	TASK_CHECK(!rtmp_flow_blocked(&b.conn.flow));

	harness_exit(&a);
	harness_exit(&b);
	return 0;
}


/* ----------------------------------------------------------------------- */
/* credit group                                                            */
/* ----------------------------------------------------------------------- */

static int case_block_and_resume(void)
{
	struct harness h;
	uint8_t video[300];
	size_t sent0;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(video, sizeof(video), 0x10);

	/* window 64; the SPB reply itself emits a 16 byte control chunk */
	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.wire->end == 16);
	sent0 = h.wire->end;

	/* first 140 byte chunk is allowed even though it passes the window */
	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);
	TASK_CHECK(h.wire->end == sent0 + 140);
	TASK_CHECK(h.conn.flow.sent == 156);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);   /* remainder queued */

	/* valid ACK releases credit and drains the next 129 byte chunk */
	err = send_ack(&h, 156);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.acked == 156);
	TASK_CHECK(h.wire->end == 156 + 129);
	TASK_CHECK(h.conn.flow.sent == 285);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);

	/* duplicate and stale ACKs release nothing and add no wire bytes;
	 * they are ignored rather than treated as a connection error */
	err = send_ack(&h, 156);
	TASK_CHECK(!err);
	err = send_ack(&h, 100);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.acked == 156);
	TASK_CHECK(h.wire->end == 285);

	/* future ACK (beyond sent) is likewise ignored */
	err = send_ack(&h, 400);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.acked == 156);
	TASK_CHECK(h.wire->end == 285);

	err = send_ack(&h, 285);
	TASK_CHECK(!err);

	/* final chunk: 1 header byte + 44 payload bytes; message complete */
	TASK_CHECK(h.wire->end == 330);
	TASK_CHECK(h.conn.flow.sent == 330);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);

	harness_exit(&h);
	return 0;
}


static int case_ack_wraparound(void)
{
	struct rtmp_flow flow;
	const uint64_t sent = 0x1000000F0ULL;   /* controlled base, no 4 GB send */
	int err = ensure_libre();

	TASK_CHECK(!err);

	rtmp_flow_reset(&flow);
	flow.sent = sent;

	/* wire value 0x20 expands to 0x100000020 across the 32 bit boundary */
	err = rtmp_flow_ack(&flow, 0x20);
	TASK_CHECK(!err);
	TASK_CHECK(flow.acked == 0x100000020ULL);

	/* stale acknowledgement below the accepted position is rejected */
	err = rtmp_flow_ack(&flow, 0x10);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(flow.acked == 0x100000020ULL);

	/* duplicate is rejected */
	err = rtmp_flow_ack(&flow, 0x20);
	TASK_CHECK(err == EPROTO);

	/* future acknowledgement: natural expansion passes the send position */
	err = rtmp_flow_ack(&flow, 0xF8);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(flow.acked == 0x100000020ULL);

	/* a normal low-position connection rejects a wrapped value as future */
	rtmp_flow_reset(&flow);
	flow.sent = 1000;
	err = rtmp_flow_ack(&flow, 0xFFFFFFF0u);
	TASK_CHECK(err == EPROTO);
	TASK_CHECK(flow.acked == 0);

	return 0;
}


static int case_control_priority(void)
{
	struct harness h;
	uint8_t video[300];
	size_t after_video;
	size_t after_control;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(video, sizeof(video), 0x20);

	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);
	after_video = h.wire->end;
	TASK_CHECK(list_count(&h.conn.sendq) == 1);

	/* control message overtakes the blocked media on the control CSID */
	err = rtmp_control(&h.conn, RTMP_TYPE_USER_CONTROL_MSG,
			   RTMP_EVENT_PING_RESPONSE, 4242u);
	TASK_CHECK(!err);
	after_control = h.wire->end;
	TASK_CHECK(after_control > after_video);

	/* media is still queued, untouched, in submission order */
	TASK_CHECK(list_count(&h.conn.sendq) == 1);
	TASK_CHECK(h.conn.sendq.head->data != NULL);
	{
		struct rtmp_sendq_ent *ent = h.conn.sendq.head->data;
		TASK_CHECK(!ent->control);
		TASK_CHECK(ent->cs.off == TEST_CHUNK_SIZE);
		TASK_CHECK(ent->cs.hdr.chunk_id == TEST_VIDEO_CSID);
	}

	/* AMF commands do not get control priority */
	{
		static const uint8_t amf[] = {0x02, 0x00, 0x03, 'x', 'y', 'z'};
		err = rtmp_send_amf_command(&h.conn, 0, RTMP_CHUNK_ID_CONN,
					    RTMP_TYPE_AMF0, 0, amf, sizeof(amf));
		TASK_CHECK(!err);
		/* blocked behind the video, nothing new on the wire */
		TASK_CHECK(h.wire->end == after_control);
		TASK_CHECK(list_count(&h.conn.sendq) == 2);
	}

	harness_exit(&h);
	return 0;
}


static int case_next_message_recovers(void)
{
	struct harness h;
	uint8_t big[600];
	uint8_t small[64];
	size_t queue_before;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(big, sizeof(big), 0x30);
	fill_payload(small, sizeof(small), 0x40);

	err = set_bandwidth(&h, 128, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, big, sizeof(big));
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);
	queue_before = h.wire->end;

	/* walk the large message to completion with ACKs; no resends */
	for (unsigned i = 0;
	     i < 16 && list_count(&h.conn.sendq);
	     i++) {
		uint64_t target = h.conn.flow.sent;
		err = send_ack(&h, (uint32_t)target);
		TASK_CHECK(!err || err == EPROTO);
	}
	TASK_CHECK(list_count(&h.conn.sendq) == 0);
	TASK_CHECK(h.wire->end > queue_before);

	/* the following message flows normally under fresh credit */
	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 200, 0,
				 RTMP_TYPE_AUDIO, 1, small, sizeof(small));
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);
	TASK_CHECK(h.wire->end > queue_before);

	harness_exit(&h);
	return 0;
}


static int case_handshake_counter(void)
{
	struct harness h;
	static const uint8_t sig[100] = {3};
	uint8_t video[300];
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	/* model the handshake: its bytes start the cumulative send position */
	err = send_packet(&h.conn, sig, sizeof(sig));
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.sent == sizeof(sig));
	TASK_CHECK(h.wire->end == sizeof(sig));

	fill_payload(video, sizeof(video), 0x80);

	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.sent == sizeof(sig) + 16);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);

	/* handshake plus control already passed the window, so the message
	 * is fully queued and no queued byte is counted as handed to TCP */
	TASK_CHECK(list_count(&h.conn.sendq) == 1);
	TASK_CHECK(h.conn.flow.sent == 100u + 16u);
	TASK_CHECK(h.wire->end == h.conn.flow.sent);

	/* an ACK covering the outstanding bytes releases the first chunk */
	err = send_ack(&h, 116);
	TASK_CHECK(!err);
	TASK_CHECK(h.conn.flow.sent == 116u + 140u);
	TASK_CHECK(h.wire->end == h.conn.flow.sent);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);

	harness_exit(&h);
	return 0;
}


static int case_caller_releases_payload(void)
{
	struct harness h;
	struct rtmp_dechunker *rd = NULL;
	struct collector col;
	uint8_t video[300];
	uint8_t expected[300];
	struct mbuf *in;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(video, sizeof(video), 0x90);
	memcpy(expected, video, sizeof(video));

	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);

	/* the caller is free to release/reuse its buffer immediately: the
	 * library owns a copy of the queued remainder */
	memset(video, 0xa5, sizeof(video));

	err = send_ack(&h, 156);
	TASK_CHECK(!err);
	err = send_ack(&h, 285);
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);

	memset(&col, 0, sizeof(col));
	err = rtmp_dechunker_alloc(&rd, TEST_CHUNK_SIZE, collector_h, &col);
	TASK_CHECK(!err);
	in = mbuf_alloc(h.wire->end);
	mbuf_write_mem(in, h.wire->buf, h.wire->end);
	in->pos = 0;
	err = feed_all(rd, in);
	TASK_CHECK(!err);

	/* reconstructed media still matches the original payload */
	TASK_CHECK(col.hdr.type_id == RTMP_TYPE_VIDEO);
	TASK_CHECK(mbuf_get_left(col.payload) == sizeof(expected));
	TASK_CHECK(!memcmp(col.payload->buf, expected, sizeof(expected)));

	mem_deref(in);
	mem_deref(col.payload);
	mem_deref(rd);
	harness_exit(&h);
	return 0;
}


static int case_reentrant_control(void)
{
	struct harness h;
	size_t before;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);
	before = h.wire->end;

	/* emulate an outer drain already running when a receive callback
	 * emits a control message: the nested pump must not re-enter */
	h.conn.pump_active = true;
	err = rtmp_control(&h.conn, RTMP_TYPE_USER_CONTROL_MSG,
			   RTMP_EVENT_PING_RESPONSE, 7u);
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);
	TASK_CHECK(h.wire->end == before);   /* nested drain suppressed */

	/* once the outer drain finishes, the queued control goes out */
	h.conn.pump_active = false;
	err = rtmp_conn_pump(&h.conn);
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);
	TASK_CHECK(h.wire->end > before);

	harness_exit(&h);
	return 0;
}


/* ----------------------------------------------------------------------- */
/* wire group                                                              */
/* ----------------------------------------------------------------------- */

static int case_dechunker_equivalence(void)
{
	struct harness h;
	struct rtmp_dechunker *rd = NULL;
	struct collector col;
	uint8_t video[300];
	struct mbuf *in;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(video, sizeof(video), 0x50);

	err = set_bandwidth(&h, 64, RTMP_BW_LIMIT_HARD);
	TASK_CHECK(!err);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 1);

	/* ACK until the whole message is on the wire */
	err = send_ack(&h, 156);
	TASK_CHECK(!err);
	err = send_ack(&h, 285);
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);

	memset(&col, 0, sizeof(col));
	err = rtmp_dechunker_alloc(&rd, TEST_CHUNK_SIZE, collector_h, &col);
	TASK_CHECK(!err);

	in = mbuf_alloc(h.wire->end);
	TASK_CHECK(in != NULL);
	mbuf_write_mem(in, h.wire->buf, h.wire->end);
	in->pos = 0;

	err = feed_all(rd, in);
	TASK_CHECK(!err);

	/* control message + one complete video message */
	TASK_CHECK(col.count == 2);
	TASK_CHECK(col.hdr.type_id == RTMP_TYPE_VIDEO);
	TASK_CHECK(col.hdr.timestamp == 100);
	TASK_CHECK(col.hdr.length == sizeof(video));
	TASK_CHECK(col.hdr.stream_id == 1);
	TASK_CHECK(mbuf_get_left(col.payload) == sizeof(video));
	TASK_CHECK(!memcmp(col.payload->buf + col.payload->pos,
			   video, sizeof(video)));

	mem_deref(in);
	mem_deref(col.payload);
	mem_deref(rd);
	harness_exit(&h);
	return 0;
}


static int case_manual_headers(void)
{
	struct harness h;
	uint8_t video[300];
	const uint8_t *p;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	fill_payload(video, sizeof(video), 0x60);

	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 100, 0,
				 RTMP_TYPE_VIDEO, 1, video, sizeof(video));
	TASK_CHECK(!err);

	p = h.wire->buf;

	/* type-0 basic header, chunk stream 6 */
	TASK_CHECK(p[0] == 0x06);
	/* timestamp 100 (0x000064), length 300 (0x00012c), type 9 */
	TASK_CHECK(p[1] == 0x00 && p[2] == 0x00 && p[3] == 0x64);
	TASK_CHECK(p[4] == 0x00 && p[5] == 0x01 && p[6] == 0x2c);
	TASK_CHECK(p[7] == RTMP_TYPE_VIDEO);
	/* message stream id 1, little endian */
	TASK_CHECK(p[8] == 0x01 && p[9] == 0x00 &&
		   p[10] == 0x00 && p[11] == 0x00);

	/* second chunk starts with a type-3 header on the same CSID */
	TASK_CHECK(h.wire->buf[140] == (uint8_t)((3u << 6) | TEST_VIDEO_CSID));

	/* total: 12+128, 1+128, 1+44 */
	TASK_CHECK(h.wire->end == 140u + 129u + 45u);

	harness_exit(&h);
	return 0;
}


static int case_unlimited_path(void)
{
	struct harness h;
	struct rtmp_dechunker *rd = NULL;
	struct collector col;
	uint8_t video[1000];
	struct mbuf *in;
	int err = ensure_libre();

	TASK_CHECK(!err);
	err = harness_init(&h);
	TASK_CHECK(!err);

	/* no Set Peer Bandwidth: original, unrestricted behaviour */
	TASK_CHECK(!h.conn.flow.limited);

	fill_payload(video, sizeof(video), 0x70);
	err = rtmp_conn_send_msg(&h.conn, 0, TEST_VIDEO_CSID, 333, 0,
				 RTMP_TYPE_VIDEO, 7, video, sizeof(video));
	TASK_CHECK(!err);
	TASK_CHECK(list_count(&h.conn.sendq) == 0);

	/* 1000 bytes over 128 chunk size: 7 full chunks + a 104 byte tail;
	 * wire bytes = payload + one 12 byte type-0 header + seven 1 byte
	 * type-3 continuation headers */
	{
		const size_t expect = 1000u + 12u + 7u;
		TASK_CHECK(h.wire->end == expect);
	}

	memset(&col, 0, sizeof(col));
	err = rtmp_dechunker_alloc(&rd, TEST_CHUNK_SIZE, collector_h, &col);
	TASK_CHECK(!err);
	in = mbuf_alloc(h.wire->end);
	TASK_CHECK(in != NULL);
	mbuf_write_mem(in, h.wire->buf, h.wire->end);
	in->pos = 0;
	err = feed_all(rd, in);
	TASK_CHECK(!err);
	TASK_CHECK(col.count == 1);
	TASK_CHECK(col.hdr.type_id == RTMP_TYPE_VIDEO);
	TASK_CHECK(col.hdr.timestamp == 333);
	TASK_CHECK(col.hdr.length == sizeof(video));
	TASK_CHECK(col.hdr.stream_id == 7);
	TASK_CHECK(!memcmp(col.payload->buf, video, sizeof(video)));

	mem_deref(in);
	mem_deref(col.payload);
	mem_deref(rd);
	harness_exit(&h);
	return 0;
}


/* ----------------------------------------------------------------------- */
/* case registration                                                       */
/* ----------------------------------------------------------------------- */

const struct task_case task_cases[] = {
	{ "limits", "hard_soft_dynamic",      case_hard_soft_dynamic      },
	{ "limits", "invalid_unchanged",      case_invalid_unchanged      },
	{ "limits", "window_ack_independence", case_window_ack_independence },
	{ "limits", "connection_isolation",   case_connection_isolation   },

	{ "credit", "block_and_resume",       case_block_and_resume       },
	{ "credit", "ack_wraparound",         case_ack_wraparound         },
	{ "credit", "control_priority",       case_control_priority       },
	{ "credit", "next_message_recovers",  case_next_message_recovers  },
	{ "credit", "handshake_counter",      case_handshake_counter      },
	{ "credit", "reentrant_control",      case_reentrant_control      },

	{ "wire",   "dechunker_equivalence",  case_dechunker_equivalence  },
	{ "wire",   "manual_headers",         case_manual_headers         },
	{ "wire",   "unlimited_path",         case_unlimited_path         },
	{ "wire",   "caller_releases_payload", case_caller_releases_payload },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
