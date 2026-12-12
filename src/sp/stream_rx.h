//
// Copyright 2026 Staysail Systems, Inc. <info@staysail.tech>
//
// This software is supplied under the terms of the MIT License, a
// copy of which should be located in the distribution where this
// file was obtained (LICENSE.txt).  A copy of the license may also be
// found online at https://opensource.org/licenses/MIT.
//

#ifndef SP_STREAM_RX_H
#define SP_STREAM_RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/nng_impl.h"

#ifdef __cplusplus
extern "C" {
#endif

// This is a length-prefixed message receiver for the byte-stream SP
// transports (tcp and the socket/fd transport).  The wire format is an
// 8-byte big-endian uint64 length followed by that many bytes.
//
// The receiver keeps a read permanently in flight into a staging buffer,
// so that back-to-back small messages arriving together are framed out of
// the same read instead of paying a read system call per header and per
// body.  Messages whose full frame cannot fit in the staging buffer spill
// over into a directly allocated message body.
//
// Concurrency: all calls except the stream completion callback must be
// serialized by the transport pipe lock.  The completion callback registered
// with nni_stream_rx_start runs without that lock and is expected to take
// it, exactly like a transport's own aio callback.

typedef struct nni_stream_rx nni_stream_rx;

typedef void (*nni_stream_rx_cb)(void *arg);

// Allocate a receiver bound to the given stream.  rcvmax is the
// NNG_OPT_RECVMAXSZ limit (zero means unbounded) and may be changed later
// with nni_stream_rx_set_max_size.
extern nng_err nni_stream_rx_alloc(
    nni_stream_rx **rxp, nng_stream *conn, size_t rcvmax);

extern void nni_stream_rx_free(nni_stream_rx *rx);

extern void nni_stream_rx_set_max_size(nni_stream_rx *rx, size_t rcvmax);

// Start the receiver and keep a read in flight.  cb is invoked on the
// stream completion context each time the underlying read finishes; it must
// take the pipe lock and call nni_stream_rx_io(), then consume any event
// reported by nni_stream_rx_ready().
extern void nni_stream_rx_start(
    nni_stream_rx *rx, nni_stream_rx_cb cb, void *arg);

// Handle a completed underlying read.  Called from the transport's
// completion callback with the pipe lock held.  On return, either an event
// (message or sticky error) is ready or another read has been submitted.
extern void nni_stream_rx_io(nni_stream_rx *rx);

// nni_stream_rx_ready returns true if a message or an error is waiting for
// the consumer.  Once an error becomes ready it is sticky: the connection
// must be torn down and no further reads are attempted.
extern bool nni_stream_rx_ready(nni_stream_rx *rx);

// Accessors valid while nni_stream_rx_ready() is true.
extern nni_msg *nni_stream_rx_get_msg(nni_stream_rx *rx);
extern nng_err  nni_stream_rx_get_err(nni_stream_rx *rx);

// For an EMSGSIZE error, the declared length that triggered it.
extern uint64_t nni_stream_rx_get_err_size(nni_stream_rx *rx);

// Consume the current message event (the receiver retains no reference to
// it) and continue receiving.  Returns true if another event is immediately
// ready out of bytes already staged (no read needed), false otherwise.  Must
// not be called while a sticky error is ready.
extern bool nni_stream_rx_next(nni_stream_rx *rx);

// Stop the receiver and cancel any in-flight read.  Partial messages are
// discarded and no further callbacks run.  stop() waits for an in-flight
// stream completion to finish before returning.
extern void nni_stream_rx_close(nni_stream_rx *rx);
extern void nni_stream_rx_stop(nni_stream_rx *rx);

#ifdef __cplusplus
}
#endif

#endif // SP_STREAM_RX_H
