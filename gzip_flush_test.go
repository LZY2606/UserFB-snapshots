package gziphandler

import (
	"bufio"
	"bytes"
	"compress/gzip"
	"errors"
	"io"
	"io/ioutil"
	"net"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
)

// commitRecorder is an http.ResponseWriter that records the exact order in
// which status headers, body bytes and flushes are committed to the client.
// Like the real net/http server, a Flush with no status written yet implies
// a 200 OK header.
type commitRecorder struct {
	header   http.Header
	events   []string
	code     int
	body     bytes.Buffer
	writeErr error
}

func newCommitRecorder() *commitRecorder {
	return &commitRecorder{header: http.Header{}}
}

func (r *commitRecorder) Header() http.Header { return r.header }

func (r *commitRecorder) WriteHeader(code int) {
	r.events = append(r.events, "header "+strconv.Itoa(code))
	if r.code == 0 {
		r.code = code
	}
}

func (r *commitRecorder) Write(b []byte) (int, error) {
	if r.writeErr != nil {
		r.events = append(r.events, "write:error")
		return 0, r.writeErr
	}
	r.events = append(r.events, "write "+strconv.Itoa(len(b)))
	return r.body.Write(b)
}

func (r *commitRecorder) Flush() {
	if r.code == 0 {
		r.code = http.StatusOK
		r.events = append(r.events, "header 200")
	}
	r.events = append(r.events, "flush")
}

// firstEvent returns the index of the first recorded event with the given
// prefix, or -1 if there is none.
func (r *commitRecorder) firstEvent(prefix string) int {
	for i, e := range r.events {
		if strings.HasPrefix(e, prefix) {
			return i
		}
	}
	return -1
}

// countEvents returns how many recorded events have the given prefix.
func (r *commitRecorder) countEvents(prefix string) int {
	var n int
	for _, e := range r.events {
		if strings.HasPrefix(e, prefix) {
			n++
		}
	}
	return n
}

func gzipRequest() *http.Request {
	r := httptest.NewRequest(http.MethodGet, "/", nil)
	r.Header.Set("Accept-Encoding", "gzip")
	return r
}

func gunzip(t *testing.T, b []byte) string {
	t.Helper()
	r, err := gzip.NewReader(bytes.NewReader(b))
	assert.NoError(t, err)
	out, err := ioutil.ReadAll(r)
	assert.NoError(t, err)
	assert.NoError(t, r.Close())
	return string(out)
}

// Flush with no data written yet must still get the final response headers
// to the client promptly, and must not emit a gzip trailer for the empty body.
func TestFlushCommitsHeadersWithoutBody(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.(http.Flusher).Flush()
		// No body is ever written.
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	// The client saw a final status even though nothing was written.
	assert.Equal(t, http.StatusOK, rec.code)
	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	// An empty body carries no gzip stream, not even a trailer.
	assert.Empty(t, rec.body.Bytes())
}

// A small write followed by Flush commits a gzipped response; a later large
// write cannot switch the encoding back and forth. The entity produced
// across multiple flushes is a single valid gzip stream.
func TestFlushSmallThenLargeStaysGzip(t *testing.T) {
	small := []byte(smallTestBody)
	large := []byte(testBody)
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
		w.Write(small)
		w.(http.Flusher).Flush()
		w.Write(large)
		w.(http.Flusher).Flush()
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	// The final header was committed exactly once, before any body bytes.
	assert.Equal(t, 1, rec.countEvents("header"), "events: %v", rec.events)
	hi, wi := rec.firstEvent("header"), rec.firstEvent("write")
	assert.True(t, hi >= 0 && wi >= 0 && hi < wi, "events: %v", rec.events)
	// Two flushes happened in between, yet the entity is one gzip stream.
	assert.Equal(t, 2, rec.countEvents("flush"), "events: %v", rec.events)
	assert.Equal(t, smallTestBody+testBody, gunzip(t, rec.body.Bytes()))
}

// A response known to be small via Content-Length stays plain, even across
// a Flush.
func TestFlushWithKnownSmallContentLengthStaysPlain(t *testing.T) {
	body := strings.Repeat("a", 100)
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Length", strconv.Itoa(len(body)))
		io.WriteString(w, body[:50])
		w.(http.Flusher).Flush()
		io.WriteString(w, body[50:])
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "", rec.Header().Get(contentEncoding))
	assert.Equal(t, strconv.Itoa(len(body)), rec.Header().Get(contentLength))
	assert.Equal(t, body, rec.body.String())
}

// A Content-Encoding already chosen by the handler is respected at Flush
// time: the response passes through untouched.
func TestFlushRespectsExistingContentEncoding(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Encoding", "br")
		io.WriteString(w, smallTestBody)
		w.(http.Flusher).Flush()
		io.WriteString(w, testBody)
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "br", rec.Header().Get(contentEncoding))
	assert.Equal(t, smallTestBody+testBody, rec.body.String())
}

// The content type known at Flush time drives the decision: declaring a
// compressible type and rewriting it to an incompressible one before the
// first Flush yields a plain response.
func TestFlushContentTypeRewrittenBeforeFlush(t *testing.T) {
	wrapper, err := GzipHandlerWithOpts(ContentTypes([]string{"text/plain"}))
	assert.NoError(t, err)

	handler := wrapper(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain")
		io.WriteString(w, smallTestBody)
		// Change our mind before the decision is made.
		w.Header().Set("Content-Type", "image/png")
		w.(http.Flusher).Flush()
		io.WriteString(w, testBody)
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "", rec.Header().Get(contentEncoding))
	assert.Equal(t, smallTestBody+testBody, rec.body.String())
}

// Once Flush has committed a gzipped response, rewriting the Content-Type to
// something incompressible cannot switch the response back to plain.
func TestFlushContentTypeRewrittenAfterFlush(t *testing.T) {
	wrapper, err := GzipHandlerWithOpts(ContentTypes([]string{"text/plain"}))
	assert.NoError(t, err)

	handler := wrapper(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain")
		io.WriteString(w, smallTestBody)
		w.(http.Flusher).Flush()
		// Too late: the decision is locked in.
		w.Header().Set("Content-Type", "image/png")
		io.WriteString(w, testBody)
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	assert.Equal(t, smallTestBody+testBody, gunzip(t, rec.body.Bytes()))
}

// 103 Early Hints is passed straight through: it is not treated as the final
// status and does not trigger the gzip decision or stream creation.
func TestEarlyHintsDoNotCommitGzip(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Add("Link", "</style.css>; rel=preload; as=style")
		w.WriteHeader(http.StatusEarlyHints)
		w.WriteHeader(http.StatusOK)
		// A small body follows: had 103 been treated as final or had it
		// started a gzip stream, this response could not stay plain.
		io.WriteString(w, smallTestBody)
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, []string{"header 103", "header 200", "write " + strconv.Itoa(len(smallTestBody))}, rec.events)
	assert.Equal(t, "", rec.Header().Get(contentEncoding))
	assert.Equal(t, smallTestBody, rec.body.String())
}

// With a large body after the 103, the gzip stream only starts once the
// final status is known: no bytes are emitted between the 103 and the 200.
func TestEarlyHintsBeforeLargeBody(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusEarlyHints)
		w.WriteHeader(http.StatusOK)
		io.WriteString(w, testBody)
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "header 103", rec.events[0])
	assert.Equal(t, "header 200", rec.events[1])
	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	assert.Equal(t, testBody, gunzip(t, rec.body.Bytes()))
}

// Statuses without a body must never emit a gzip trailer, even when Flush
// forces the decision.
func TestNoGzipTrailerForBodilessStatuses(t *testing.T) {
	for _, code := range []int{http.StatusNoContent, http.StatusNotModified} {
		handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(code)
			w.(http.Flusher).Flush()
		}))
		rec := newCommitRecorder()
		handler.ServeHTTP(rec, gzipRequest())

		assert.Equal(t, code, rec.code, "status %d", code)
		assert.Equal(t, "", rec.Header().Get(contentEncoding), "status %d", code)
		assert.Empty(t, rec.body.Bytes(), "status %d", code)
	}
}

// A HEAD-like response (Content-Length set, no body bytes) commits the same
// headers a GET would send, but never emits a gzip trailer.
func TestNoGzipTrailerForHeadLikeResponse(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Length", strconv.Itoa(len(testBody)))
		w.Write(nil) // populate headers, as a HEAD handler would
		w.(http.Flusher).Flush()
	}))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	assert.Empty(t, rec.body.Bytes())
}

// Wrapping an already gzipping handler must not compress twice: the outer
// wrapper sees the Content-Encoding and passes the entity through.
func TestNestedGzipHandler(t *testing.T) {
	handler := GzipHandler(GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		io.WriteString(w, testBody)
	})))
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())

	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	// A single gzip.Reader over the body yields the original entity:
	// exactly one layer of compression was applied.
	assert.Equal(t, testBody, gunzip(t, rec.body.Bytes()))
}

// After Flush, Write and Close failures on the underlying writer, pooled
// gzip writers are still returned and Reset, so the next request starts
// from a clean state.
func TestPoolRecycledAfterUnderlyingFailures(t *testing.T) {
	handler := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Write([]byte(testBody))
		w.(http.Flusher).Flush()
	}))

	// Two requests over a broken connection: Write, Flush and Close all
	// hit the failing writer.
	for i := 0; i < 2; i++ {
		broken := newCommitRecorder()
		broken.writeErr = errors.New("connection reset by peer")
		handler.ServeHTTP(broken, gzipRequest())
	}

	// A later request over a healthy connection gets a clean gzip stream,
	// even when it reuses a pooled writer from the failed requests.
	rec := newCommitRecorder()
	handler.ServeHTTP(rec, gzipRequest())
	assert.Equal(t, "gzip", rec.Header().Get(contentEncoding))
	assert.Equal(t, testBody, gunzip(t, rec.body.Bytes()))
}

// The wrapped writer keeps the optional interfaces of the underlying
// ResponseWriter, here Flusher and Hijacker.
func TestOptionalInterfacesPreserved(t *testing.T) {
	GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, ok := w.(http.Flusher)
		assert.True(t, ok, "response writer must implement http.Flusher")
		_, ok = w.(http.Hijacker)
		assert.True(t, ok, "response writer must implement http.Hijacker")
	})).ServeHTTP(hijackableRecorder{httptest.NewRecorder()}, gzipRequest())
}

type hijackableRecorder struct {
	*httptest.ResponseRecorder
}

func (hijackableRecorder) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	return nil, nil, errors.New("no hijacking in tests")
}
