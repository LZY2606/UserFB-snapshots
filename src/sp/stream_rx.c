//
// Copyright 2026 Staysail Systems, Inc. <info@staysail.tech>
//
// This software is supplied under the terms of the MIT License, a
// copy of which should be located in the distribution where this
// file was obtained (LICENSE.txt).  A copy of the license may also be
// found online at https://opensource.org/licenses/MIT.
//

#include "stream_rx.h"

#include <string.h>

#include "core/defs.h"
#include "core/nng_impl.h"

// Staging buffer size.  Small messages (the common case, including the
// 8-byte length prefix) live entirely here; a single read can therefore
// frame several back-to-back messages.  A message spills into a directly
// allocated body once its full frame cannot fit in this buffer.
#define NNI_STREAM_RX_BUFSZ 4096

struct nni_stream_rx {
	nng_stream      *conn;
	nni_aio          aio;
	nni_stream_rx_cb cb;
	void            *cbarg;
	size_t           rcvmax;

	uint8_t          buf[NNI_STREAM_RX_BUFSZ];
	size_t           head; // start of unconsumed bytes in buf
	size_t           tail; // end of valid bytes in buf

	// Large message spill-over: when non-NULL, reads go straight into
	// its body instead of the staging buffer.
	nni_msg         *msg;
	size_t           msggot;
	uint64_t         msglen;

	// Completed event waiting for the transport to hand it upward.  At
	// most one framed event is outstanding at a time.  While it is pending
	// the pending frame is never touched, but reads may still prefetch any
	// later frames into the free tail space.  Compaction is only performed
	// when no read is in flight, so an active read's target never moves.
	nni_msg         *ready_msg;
	nng_err          ready_err;
	uint64_t         ready_len; // declared length for EMSGSIZE
	bool             ready;
	bool             reading; // a stream read is in flight
	bool             closed;
};

static bool nni_stream_rx_submit(nni_stream_rx *rx);
static void nni_stream_rx_drain(nni_stream_rx *rx);
static void nni_stream_rx_fail(nni_stream_rx *rx, nng_err rv, uint64_t len);
static void nni_stream_rx_aio_cb(void *arg);

static void
nni_stream_rx_aio_cb(void *arg)
{
	nni_stream_rx *rx = arg;

	// The transport callback takes the pipe lock and calls
	// nni_stream_rx_io() under it.
	if (rx->cb != NULL) {
		rx->cb(rx->cbarg);
	}
}

static void
nni_stream_rx_fail(nni_stream_rx *rx, nng_err rv, uint64_t len)
{
	rx->reading   = false;
	rx->ready     = true;
	rx->ready_err = rv;
	rx->ready_len = len;
	rx->ready_msg = NULL;
	if (rx->msg != NULL) {
		nni_msg_free(rx->msg);
		rx->msg = NULL;
	}
}

// Parse whole messages out of the staging buffer until one complete message
// (or an error) becomes the pending event, or only a partial frame remains.
//
// A read is (re)armed only when the bytes already staged cannot form the
// next message.  As long as complete frames remain buffered, the consumer
// drains them with no read system calls, which keeps the reads-per-message
// ratio close to one read per buffer fill rather than one per message.
static void
nni_stream_rx_drain(nni_stream_rx *rx)
{
	for (;;) {
		size_t   avail = rx->tail - rx->head;
		uint8_t *hdr;
		uint64_t len;

		if (rx->ready) {
			// One event is already waiting for the consumer.  Do not
			// read or compact anything until it is taken: keeping the
			// outstanding read's target and the buffered bytes perfectly
			// stable is what guarantees byte-exact framing under
			// concurrent reads and consumes.
			return;
		}
		if (avail < sizeof(uint64_t)) {
			// Not enough for a length word yet.
			break;
		}
		hdr = rx->buf + rx->head;
		NNI_GET64(hdr, len);

		// Reserved bits set or impossibly large: refuse before
		// allocating anything, so a hostile length cannot trigger a
		// huge allocation.
		if (!nni_msg_size_valid(len)) {
			nni_stream_rx_fail(rx, NNG_EMSGSIZE, len);
			return;
		}
		// Enforce the receive limit strictly.  A length exactly at
		// the limit is still legal.
		if ((len > rx->rcvmax) && (rx->rcvmax > 0)) {
			nni_stream_rx_fail(rx, NNG_EMSGSIZE, len);
			return;
		}

		if (len <= avail - sizeof(uint64_t)) {
			// Whole message is staged (this includes len == 0).
			nni_msg *m;
			nng_err  rv;
			if ((rv = nni_msg_alloc(&m, (size_t) len)) != NNG_OK) {
				nni_stream_rx_fail(rx, rv, len);
				return;
			}
			if (len != 0) {
				memcpy(nni_msg_body(m),
				    hdr + sizeof(uint64_t), (size_t) len);
			}
			rx->head += sizeof(uint64_t) + (size_t) len;
			if (rx->head == rx->tail) {
				rx->head = 0;
				rx->tail = 0;
			}
			rx->ready_msg = m;
			rx->ready_err = NNG_OK;
			rx->ready     = true;
			return;
		}

		// Incomplete message.  If its full frame (length word plus
		// body) can fit in the staging buffer, wait for more bytes
		// there.  Otherwise spill the body into a message.
		if (len <= (sizeof(rx->buf) - sizeof(uint64_t))) {
			break;
		}

		{
			nni_msg *m;
			nng_err  rv;
			size_t   staged = avail - sizeof(uint64_t);
			if ((rv = nni_msg_alloc(&m, (size_t) len)) != NNG_OK) {
				nni_stream_rx_fail(rx, rv, len);
				return;
			}
			if (staged != 0) {
				memcpy(nni_msg_body(m),
				    hdr + sizeof(uint64_t), staged);
			}
			rx->msg    = m;
			rx->msggot = staged;
			rx->msglen = len;
			rx->head   = 0;
			rx->tail   = 0;
			break;
		}
	}

	// The staged bytes cannot form the next message yet, so arm another
	// read.  Compaction (which moves bytes) only happens inside submit()
	// while no read is in flight, so an outstanding read's target address
	// can never be moved.
	nni_stream_rx_submit(rx);
}

// Arm a read if the receiver is open, idle, and has space.  Returns true if
// a read was submitted.
static bool
nni_stream_rx_submit(nni_stream_rx *rx)
{
	nni_iov iov;

	if (rx->closed || rx->reading || rx->ready ||
	    (rx->ready_err != NNG_OK)) {
		return (false);
	}
	if (rx->msg != NULL) {
		iov.iov_buf = ((uint8_t *) nni_msg_body(rx->msg)) + rx->msggot;
		iov.iov_len = (size_t) (rx->msglen - rx->msggot);
		if (iov.iov_len == 0) {
			return (false);
		}
	} else {
		// A read may already be feeding bytes that will form the next
		// event while one event is pending.  Only compact when no read
		// is outstanding, so the bytes an active read points at cannot
		// move underneath it.
		if (rx->head > 0 && !rx->reading) {
			// Compact the unconsumed bytes to the front so the
			// free space at the end becomes usable again.
			size_t used = rx->tail - rx->head;
			if (used != 0) {
				memmove(rx->buf, rx->buf + rx->head, used);
			}
			rx->tail = used;
			rx->head = 0;
		}
		iov.iov_buf = rx->buf + rx->tail;
		iov.iov_len = sizeof(rx->buf) - rx->tail;
		if (iov.iov_len == 0) {
			// Staging buffer is completely full; the consumer must
			// drain the pending event before more can be read.
			return (false);
		}
	}
	rx->reading = true;
	nni_aio_set_iov(&rx->aio, 1, &iov);
	nng_stream_recv(rx->conn, &rx->aio);
	return (true);
}

nng_err
nni_stream_rx_alloc(nni_stream_rx **rxp, nng_stream *conn, size_t rcvmax)
{
	nni_stream_rx *rx;

	if ((rx = NNI_ALLOC_STRUCT(rx)) == NULL) {
		return (NNG_ENOMEM);
	}
	rx->conn   = conn;
	rx->rcvmax = rcvmax;
	nni_aio_init(&rx->aio, nni_stream_rx_aio_cb, rx);
	*rxp = rx;
	return (NNG_OK);
}

void
nni_stream_rx_free(nni_stream_rx *rx)
{
	if (rx == NULL) {
		return;
	}
	nni_aio_fini(&rx->aio);
	if (rx->msg != NULL) {
		nni_msg_free(rx->msg);
	}
	if (rx->ready_msg != NULL) {
		nni_msg_free(rx->ready_msg);
	}
	NNI_FREE_STRUCT(rx);
}

void
nni_stream_rx_set_max_size(nni_stream_rx *rx, size_t rcvmax)
{
	rx->rcvmax = rcvmax;
}

void
nni_stream_rx_start(nni_stream_rx *rx, nni_stream_rx_cb cb, void *arg)
{
	rx->cb    = cb;
	rx->cbarg = arg;
	nni_stream_rx_submit(rx);
}

void
nni_stream_rx_io(nni_stream_rx *rx)
{
	nng_err rv;
	size_t  n;

	if (rx->closed) {
		return;
	}
	rx->reading = false;

	if ((rv = nni_aio_result(&rx->aio)) != NNG_OK) {
		// A zero-length read (peer closed) arrives here as
		// NNG_ECONNSHUT; any partial frame is never delivered.
		nni_stream_rx_fail(rx, rv, 0);
		return;
	}

	n = nni_aio_count(&rx->aio);

	if (rx->msg != NULL) {
		// Filling the body of a large message.  The read was sized
		// exactly to the remaining body, so no bytes of any other
		// message can share it.
		rx->msggot += n;
		if (rx->msggot < rx->msglen) {
			nni_stream_rx_submit(rx);
			return;
		}
		rx->ready_msg = rx->msg;
		rx->msg       = NULL;
		rx->ready_err = NNG_OK;
		rx->ready     = true;
		// Continue reading subsequent frames into any tail space.
		nni_stream_rx_drain(rx);
		return;
	}

	rx->tail += n;
	nni_stream_rx_drain(rx);
}

bool
nni_stream_rx_ready(nni_stream_rx *rx)
{
	return (rx->ready);
}

nni_msg *
nni_stream_rx_get_msg(nni_stream_rx *rx)
{
	return (rx->ready_msg);
}

nng_err
nni_stream_rx_get_err(nni_stream_rx *rx)
{
	return (rx->ready_err);
}

uint64_t
nni_stream_rx_get_err_size(nni_stream_rx *rx)
{
	return (rx->ready_len);
}

bool
nni_stream_rx_next(nni_stream_rx *rx)
{
	// Consume the delivered event.
	rx->ready     = false;
	rx->ready_err = NNG_OK;
	rx->ready_len = 0;
	rx->ready_msg = NULL;

	// Bytes already staged may contain the next message; the read is
	// (re)armed once there is room, after safe compaction.
	nni_stream_rx_drain(rx);
	return (rx->ready);
}

void
nni_stream_rx_close(nni_stream_rx *rx)
{
	rx->closed = true;
	nni_aio_close(&rx->aio);
}

void
nni_stream_rx_stop(nni_stream_rx *rx)
{
	rx->closed = true;
	nni_aio_stop(&rx->aio);
}
