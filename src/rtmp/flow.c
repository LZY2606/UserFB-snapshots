/**
 * @file rtmp/flow.c  Real Time Messaging Protocol (RTMP) -- Sender Flow Control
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
#include <re_list.h>
#include <re_rtmp.h>
#include "rtmp.h"


/**
 * Reset the sender flow-control state, e.g. when a (re-)connect starts a
 * fresh RTMP session.
 *
 * @param flow Sender flow-control state
 */
void rtmp_flow_reset(struct rtmp_flow *flow)
{
	if (!flow)
		return;

	flow->limited    = false;
	flow->limit_type = 0;
	flow->window     = 0;
	flow->sent       = 0;
	flow->acked      = 0;
}


/**
 * Apply a Set Peer Bandwidth message to the sender window.
 *
 * RTMP limit semantics:
 * - hard (0):    the new window replaces the current window
 * - soft (1):    the smaller of the current and the new window wins;
 *                when no limit exists yet the new window is taken
 * - dynamic (2): handled like hard only while a hard limit is active,
 *                otherwise ignored
 *
 * A zero window or an unknown limit type is a protocol error and leaves
 * the existing state untouched.
 *
 * @param flow  Sender flow-control state
 * @param window Requested window size in bytes
 * @param limit Limit type, see enum rtmp_bw_limit
 *
 * @return 0 if success, EPROTO for an invalid window or limit type
 */
int rtmp_flow_set_bandwidth(struct rtmp_flow *flow, uint32_t window,
			    uint8_t limit)
{
	if (!flow || !window || window > RTMP_FLOW_WINDOW_MAX)
		return EPROTO;

	switch (limit) {

	case RTMP_BW_LIMIT_HARD:
		flow->limited    = true;
		flow->limit_type = RTMP_BW_LIMIT_HARD;
		flow->window     = window;
		break;

	case RTMP_BW_LIMIT_SOFT:
		if (!flow->limited) {
			flow->limited    = true;
			flow->limit_type = RTMP_BW_LIMIT_SOFT;
			flow->window     = window;
		}
		else if (window < flow->window) {
			flow->window     = window;
			flow->limit_type = RTMP_BW_LIMIT_SOFT;
		}
		break;

	case RTMP_BW_LIMIT_DYNAMIC:
		/* dynamic only acts while a hard limit is in effect */
		if (flow->limited &&
		    flow->limit_type == RTMP_BW_LIMIT_HARD) {
			flow->window = window;
		}
		break;

	default:
		return EPROTO;
	}

	return 0;
}


/**
 * Expand a 32-bit RTMP acknowledgement to the current 64-bit send position
 * and validate it.
 *
 * Only acknowledgements that advance monotonically and do not pass the
 * cumulative send position release credit. Duplicate, stale and future
 * acknowledgements are ignored. Among the 64 bit values congruent to the
 * 32 bit wire value, the largest one not exceeding the send position is
 * chosen, which transparently handles 32-bit wrap without sending 4 GB.
 *
 * @param flow   Sender flow-control state
 * @param ack32  Wire acknowledgement value
 *
 * @return 0 if the acknowledgement was accepted, otherwise error code
 */
int rtmp_flow_ack(struct rtmp_flow *flow, uint32_t ack32)
{
	uint64_t base;
	uint64_t candidate;
	uint64_t best;

	if (!flow)
		return EINVAL;

	base = flow->sent & ~(uint64_t)0xffffffffULL;

	/* values congruent to ack32, around the current send position */
	best = 0;

	candidate = base + ack32;
	if (candidate <= flow->sent && candidate > best)
		best = candidate;

	if (base >= 0x100000000ULL) {
		candidate = base + ack32 - 0x100000000ULL;
		if (candidate <= flow->sent && candidate > best)
			best = candidate;
	}

	candidate = base + ack32 + 0x100000000ULL;
	if (candidate <= flow->sent && candidate > best)
		best = candidate;

	/* no expansion at or below the send position: future acknowledgement */
	if (!best)
		return EPROTO;

	/* monotonic forward movement; duplicates and stale ACKs release nothing */
	if (best <= flow->acked)
		return EPROTO;

	flow->acked = best;

	return 0;
}


/**
 * Account bytes successfully handed to TCP. Bytes merely queued inside the
 * RTMP layer are not counted until they are emitted.
 *
 * @param flow      Sender flow-control state
 * @param num_bytes Number of wire bytes handed to TCP
 */
void rtmp_flow_account_sent(struct rtmp_flow *flow, size_t num_bytes)
{
	if (!flow)
		return;

	flow->sent += num_bytes;
}


/**
 * Check whether another media chunk may be committed.
 *
 * A connection without a peer bandwidth limit is never blocked. With a
 * limit, the sender may commit a chunk while the unacknowledged byte count
 * is below the window, even if that chunk then crosses it; once the window
 * is reached it stops at the chunk boundary. Because outstanding starts at
 * zero, a window smaller than a single chunk still lets the first chunk
 * out, so the sender can never deadlock.
 *
 * @param flow Sender flow-control state
 *
 * @return true when media chunk submission must wait
 */
bool rtmp_flow_blocked(const struct rtmp_flow *flow)
{
	if (!flow || !flow->limited)
		return false;

	return (flow->sent - flow->acked) >= flow->window;
}
