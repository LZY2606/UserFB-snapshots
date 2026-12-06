// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import "net/http"

// commitTracker wraps the real http.ResponseWriter for a request. It records
// the first final response commit (the first WriteHeader call or the first
// Write, which implicitly commits status 200) and optionally isolates all
// writes made during error handling after the response was already committed.
//
// Only ordinary non-streaming responses are covered: Flush, Hijack and
// streaming semantics are intentionally not implemented.
type commitTracker struct {
	http.ResponseWriter

	committed  bool
	discarding bool
	// discardHeaders holds a private header map while discarding so that
	// header mutations made by error handling cannot reach the already
	// committed response headers.
	discardHeaders http.Header
}

func (t *commitTracker) Header() http.Header {
	if t.discarding {
		if t.discardHeaders == nil {
			t.discardHeaders = make(http.Header)
		}
		return t.discardHeaders
	}
	return t.ResponseWriter.Header()
}

func (t *commitTracker) WriteHeader(statusCode int) {
	if t.discarding {
		return
	}
	if !t.committed {
		t.committed = true
		t.ResponseWriter.WriteHeader(statusCode)
	}
}

func (t *commitTracker) Write(p []byte) (int, error) {
	if t.discarding {
		// Report the write as consumed so callers (e.g. http.Error) do not
		// treat the isolation as a write failure.
		return len(p), nil
	}
	if !t.committed {
		t.committed = true
	}
	return t.ResponseWriter.Write(p)
}

// Committed reports whether the first final response status or body has been
// submitted.
func (t *commitTracker) Committed() bool {
	return t.committed
}

// setDiscarding toggles write isolation. While discarding, Write and
// WriteHeader calls are dropped and Header returns a private map.
func (t *commitTracker) setDiscarding(discard bool) {
	t.discarding = discard
}
