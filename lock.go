package secure

import (
	"bufio"
	"net"
	"net/http"
)

// lockResponseWriter wraps an http.ResponseWriter so that the explicitly configured
// cross-origin isolation headers (Cross-Origin-Opener-Policy, Cross-Origin-Embedder-Policy
// and Cross-Origin-Resource-Policy) are re-asserted on the final response commit.
//
// Commit handling:
//   - WriteHeader calls with a provisional 1xx status code (such as 100 Continue or
//     103 Early Hints) are forwarded untouched and do not trigger the lock; any number of
//     them may be sent before the final response.
//   - The first non-1xx WriteHeader, the first Write (which implicitly commits a 200), or
//     the first Flush on a streaming response applies the configured header values right
//     before forwarding the commit, so downstream overwrites and deletions cannot win.
//   - Once the final response has been committed, further WriteHeader calls are ignored,
//     matching the standard net/http contract.
//
// Capability boundaries: only the optional interfaces the wrapped ResponseWriter itself
// implements are exposed. Writers that support http.Flusher keep working through Flush,
// and writers that support http.Hijacker keep working through Hijack; a writer that
// implements neither still fails the same type assertions downstream, so existing
// capability probes keep their original results. Other optional interfaces are not
// re-implemented by the wrapper; Unwrap returns the underlying ResponseWriter (used by
// http.ResponseController on Go versions that support it).
type lockResponseWriter struct {
	http.ResponseWriter
	lock      http.Header
	committed bool
}

// lockFlushWriter is used when the underlying writer supports http.Flusher.
type lockFlushWriter struct {
	*lockResponseWriter
}

// lockHijackWriter is used when the underlying writer supports http.Hijacker.
type lockHijackWriter struct {
	*lockResponseWriter
}

// lockFlushHijackWriter is used when the underlying writer supports both
// http.Flusher and http.Hijacker.
type lockFlushHijackWriter struct {
	*lockResponseWriter
}

// newLockResponseWriter wraps w while preserving its optional streaming capabilities.
// When the underlying writer is not an http.Flusher, the returned writer is not one
// either; the same rule applies to http.Hijacker.
func newLockResponseWriter(w http.ResponseWriter, lock http.Header) http.ResponseWriter {
	base := &lockResponseWriter{
		ResponseWriter: w,
		lock:           lock,
	}

	_, isFlusher := w.(http.Flusher)
	_, isHijacker := w.(http.Hijacker)

	switch {
	case isFlusher && isHijacker:
		return &lockFlushHijackWriter{base}
	case isFlusher:
		return &lockFlushWriter{base}
	case isHijacker:
		return &lockHijackWriter{base}
	default:
		return base
	}
}

// WriteHeader forwards provisional 1xx responses untouched and applies the locked
// headers before any final (non-1xx) response is committed.
func (l *lockResponseWriter) WriteHeader(code int) {
	if l.committed {
		return
	}

	if code >= 100 && code < 200 {
		// Provisional response: the lock is held back for the final commit.
		l.ResponseWriter.WriteHeader(code)

		return
	}

	l.applyLock()

	l.committed = true
	l.ResponseWriter.WriteHeader(code)
}

// Write applies the lock on the implicit first commit and otherwise delegates unchanged.
func (l *lockResponseWriter) Write(p []byte) (int, error) {
	if !l.committed {
		l.applyLock()
		l.committed = true
	}

	return l.ResponseWriter.Write(p)
}

// Unwrap exposes the wrapped writer so that http.ResponseController and other
// interface-based helpers can reach capabilities the wrapper does not re-implement.
func (l *lockResponseWriter) Unwrap() http.ResponseWriter {
	return l.ResponseWriter
}

// Flush applies the lock on the first streaming flush, which implicitly commits the
// response, and then delegates to the underlying flusher.
func (l *lockFlushWriter) Flush() {
	l.prepareFlush()
	l.ResponseWriter.(http.Flusher).Flush()
}

// Flush applies the lock on the first streaming flush, which implicitly commits the
// response, and then delegates to the underlying flusher.
func (l *lockFlushHijackWriter) Flush() {
	l.prepareFlush()
	l.ResponseWriter.(http.Flusher).Flush()
}

// Hijack hands the connection over to the caller. A hijacked connection bypasses the
// normal response lifecycle, so the lock is no longer applied afterwards.
func (l *lockHijackWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	l.lockResponseWriter.committed = true

	return l.ResponseWriter.(http.Hijacker).Hijack()
}

// Hijack hands the connection over to the caller. A hijacked connection bypasses the
// normal response lifecycle, so the lock is no longer applied afterwards.
func (l *lockFlushHijackWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	l.lockResponseWriter.committed = true

	return l.ResponseWriter.(http.Hijacker).Hijack()
}

// prepareFlush is shared by the flushing variants: a flush commits any not-yet-committed
// response, so the locked headers must be in place first.
func (l *lockResponseWriter) prepareFlush() {
	if !l.committed {
		l.applyLock()
		l.committed = true
	}
}

// ensureLocked applies the configured headers to a response that has not been committed
// yet. It covers the implicit default response the HTTP server emits when the handler
// chain returns without writing anything, and is a no-op after a real commit.
func (l *lockResponseWriter) ensureLocked() {
	if !l.committed {
		l.applyLock()
	}
}

// applyLock restores the configured values on the wrapped writer's header map without
// touching any other header, including application headers and Set-Cookie.
func (l *lockResponseWriter) applyLock() {
	for key, values := range l.lock {
		l.Header()[key] = append([]string(nil), values...)
	}
}

// lockedHeaderWriter is implemented by every concrete lock wrapper variant through
// the embedded *lockResponseWriter, including the flusher and hijacker wrappers.
type lockedHeaderWriter interface {
	ensureLocked()
}

// lockResponseWriter wraps w when response header locking is active and returns w
// unchanged otherwise, so the default behavior stays identical when the option is off.
func (s *Secure) lockResponseWriter(w http.ResponseWriter) http.ResponseWriter {
	if s.lockHeaders == nil {
		return w
	}

	return newLockResponseWriter(w, s.lockHeaders)
}

// ensureLockedHeaders makes sure a still-uncommitted response carries the locked
// headers before the middleware returns. Writers that were not wrapped (locking
// disabled or no cross-origin isolation header configured) are left untouched.
func (s *Secure) ensureLockedHeaders(w http.ResponseWriter) {
	if s.lockHeaders == nil {
		return
	}

	if locked, ok := w.(lockedHeaderWriter); ok {
		locked.ensureLocked()
	}
}
