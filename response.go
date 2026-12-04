// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import "net/http"

// commitTrackingWriter wraps the real response writer so that direct calls to
// Response.Write or Response.WriteHeader mark the context response as committed
// in the same way Context.Write and Context.WriteWithStatus do.
//
// Only the ordinary, non-streaming ResponseWriter surface is implemented; no
// Flusher, Hijacker or similar behavior is added.
type commitTrackingWriter struct {
	http.ResponseWriter
	context *Context
}

func (w *commitTrackingWriter) WriteHeader(statusCode int) {
	w.context.markCommitted()
	w.ResponseWriter.WriteHeader(statusCode)
}

func (w *commitTrackingWriter) Write(data []byte) (int, error) {
	w.context.markCommitted()
	return w.ResponseWriter.Write(data)
}

// discardResponseWriter absorbs every write without touching any real response.
// It is installed while an error is being handled after the response has already
// been committed, so error handling cannot alter the status, headers or body of
// the response that is already on the wire.
type discardResponseWriter struct {
	header http.Header
}

func (w *discardResponseWriter) Header() http.Header {
	if w.header == nil {
		w.header = make(http.Header)
	}
	return w.header
}

func (w *discardResponseWriter) Write(data []byte) (int, error) {
	return len(data), nil
}

func (w *discardResponseWriter) WriteHeader(int) {}
