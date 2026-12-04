package gziphandler

import (
	"bytes"
	"compress/gzip"
	"errors"
	"io"
	"io/ioutil"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/stretchr/testify/assert"
)

// ---------------------------------------------------------------------------
// contractOrderWriter records the exact order in which headers are committed,
// body bytes are written and Flush is called. It models real net/http
// semantics for 1xx statuses: an informational WriteHeader is recorded
// separately and never becomes the final status.
// ---------------------------------------------------------------------------

type contractEventKind string

const (
	contractEventHeader contractEventKind = "header"
	contractEventWrite  contractEventKind = "write"
	contractEventFlush  contractEventKind = "flush"
)

type contractEvent struct {
	kind   contractEventKind
	code   int
	n      int
	header http.Header // snapshot of the headers at WriteHeader time
	data   []byte      // copy of the bytes passed to Write
}

type contractOrderWriter struct {
	header http.Header
	events []contractEvent
	body   bytes.Buffer

	finalCode int
	infoCodes []int

	flushCount     int
	bodyLenAtFlush []int
	writeCalls     int

	// writeErrorForCall, when non-nil, is invoked with the 1-based Write call
	// number; a non-nil error makes Write fail without appending to body.
	writeErrorForCall func(call int) error
}

func (w *contractOrderWriter) Header() http.Header {
	if w.header == nil {
		w.header = make(http.Header)
	}
	return w.header
}

func (w *contractOrderWriter) WriteHeader(code int) {
	snapshot := w.Header().Clone()
	w.events = append(w.events, contractEvent{kind: contractEventHeader, code: code, header: snapshot})
	if isInformationalStatus(code) {
		w.infoCodes = append(w.infoCodes, code)
		return
	}
	if w.finalCode == 0 {
		w.finalCode = code
	}
}

func (w *contractOrderWriter) Write(p []byte) (int, error) {
	w.writeCalls++
	w.events = append(w.events, contractEvent{
		kind: contractEventWrite,
		n:    len(p),
		data: append([]byte(nil), p...),
	})
	if w.writeErrorForCall != nil {
		if err := w.writeErrorForCall(w.writeCalls); err != nil {
			return 0, err
		}
	}
	return w.body.Write(p)
}

func (w *contractOrderWriter) Flush() {
	w.flushCount++
	w.bodyLenAtFlush = append(w.bodyLenAtFlush, w.body.Len())
	w.events = append(w.events, contractEvent{kind: contractEventFlush})
}

func (w *contractOrderWriter) headerEvents() []contractEvent {
	var out []contractEvent
	for _, ev := range w.events {
		if ev.kind == contractEventHeader {
			out = append(out, ev)
		}
	}
	return out
}

func (w *contractOrderWriter) headerCodes() []int {
	evs := w.headerEvents()
	codes := make([]int, 0, len(evs))
	for _, ev := range evs {
		codes = append(codes, ev.code)
	}
	return codes
}

func (w *contractOrderWriter) kindSequence() []contractEventKind {
	kinds := make([]contractEventKind, 0, len(w.events))
	for _, ev := range w.events {
		kinds = append(kinds, ev.kind)
	}
	return kinds
}

// contractFlushDecorator wraps an order writer and counts Flush propagation,
// used to exercise optional http.Flusher discovery through nested writers.
type contractFlushDecorator struct {
	*contractOrderWriter
	flushCalls int
}

func (d *contractFlushDecorator) Flush() {
	d.flushCalls++
	d.contractOrderWriter.Flush()
}

// contractCloseNotifyWriter adds http.CloseNotifier to the order writer.
type contractCloseNotifyWriter struct {
	*contractOrderWriter
	notify chan bool
}

func (w *contractCloseNotifyWriter) CloseNotify() <-chan bool {
	return w.notify
}

// contractShortWriter always accepts only n bytes of each write (without an
// error), mirroring an underlying writer that performs short writes.
type contractShortWriter struct {
	http.ResponseWriter
	n int
}

func (s *contractShortWriter) Write(p []byte) (int, error) {
	if s.n > len(p) {
		s.n = len(p)
	}
	return s.n, nil
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

func contractRequest(method, ae string) *http.Request {
	req := httptest.NewRequest(method, "http://contract.example/stream", nil)
	if ae != "" {
		// NB: the key must be the package-level acceptEncoding constant;
		// the parameter is deliberately named ae to avoid shadowing it.
		req.Header.Set(acceptEncoding, ae)
	}
	return req
}

func serveContract(t *testing.T, w http.ResponseWriter, req *http.Request, opts []option, h http.Handler) {
	t.Helper()
	wrapper, err := GzipHandlerWithOpts(opts...)
	if err != nil {
		t.Fatalf("GzipHandlerWithOpts returned error: %v", err)
	}
	wrapper(h).ServeHTTP(w, req)
}

func contractGunzip(t *testing.T, raw []byte) []byte {
	t.Helper()
	zr, err := gzip.NewReader(bytes.NewReader(raw))
	if err != nil {
		t.Fatalf("gzip.NewReader: %v", err)
	}
	out, err := ioutil.ReadAll(zr)
	if err != nil {
		t.Fatalf("reading gzip entity: %v", err)
	}
	if err := zr.Close(); err != nil {
		t.Fatalf("closing gzip reader: %v", err)
	}
	return out
}

func contractConcat(chunks ...[]byte) []byte {
	total := 0
	for _, c := range chunks {
		total += len(c)
	}
	out := make([]byte, 0, total)
	for _, c := range chunks {
		out = append(out, c...)
	}
	return out
}

func contractGzipMagic() []byte { return []byte{0x1f, 0x8b} }

// contractStatusEarlyHints is the 103 status code (http.StatusEarlyHints
// only exists in newer Go versions; the package still targets Go 1.11).
const contractStatusEarlyHints = 103

// ---------------------------------------------------------------------------
// Contract 1: ordinary responses below MinSize stay plain.
// ---------------------------------------------------------------------------

func TestContractSmallResponseBelowMinSizeStaysPlain(t *testing.T) {
	small := []byte("tiny response body that is well below the default minimum")
	tw := &contractOrderWriter{}

	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, err := w.Write(small)
		assert.NoError(t, err)
	})
	serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

	headers := tw.headerEvents()
	if assert.Len(t, headers, 1, "exactly one final header commit") {
		assert.Equal(t, http.StatusOK, headers[0].code)
		assert.Empty(t, headers[0].header.Get(contentEncoding))
	}
	assert.Equal(t, small, tw.body.Bytes())
	assert.False(t, bytes.HasPrefix(tw.body.Bytes(), contractGzipMagic()), "small body must not be gzip")
	assert.Equal(t, http.StatusOK, tw.finalCode)
}

// ---------------------------------------------------------------------------
// Contract 2: Flush is a commit point. A small first chunk followed by a
// large chunk, with multiple Flushes, yields one continuous gzip entity that
// gzip.Reader can verify; the recorded order shows headers first and bytes
// committed at each Flush.
// ---------------------------------------------------------------------------

func TestContractStreamingSmallThenLargeMultipleFlushes(t *testing.T) {
	small := bytes.Repeat([]byte("a"), 64)   // below DefaultMinSize
	large := bytes.Repeat([]byte("b"), 4096) // above DefaultMinSize
	payload := contractConcat(small, large)

	tw := &contractOrderWriter{}
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, err := w.Write(small)
		assert.NoError(t, err)
		w.(http.Flusher).Flush()

		_, err = w.Write(large)
		assert.NoError(t, err)
		w.(http.Flusher).Flush()
	})
	serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

	// Header/encoding decision was made at the first Flush.
	headers := tw.headerEvents()
	if assert.Len(t, headers, 1, "exactly one header commit") {
		h := headers[0]
		assert.Equal(t, http.StatusOK, h.code)
		assert.Equal(t, "gzip", h.header.Get(contentEncoding))
		// Content-Type was inferred from the first (small) buffered chunk.
		assert.Equal(t, "text/plain; charset=utf-8", h.header.Get(contentType))
	}

	// Both handler Flushes propagated to the custom writer, and the first
	// Flush had already pushed compressed bytes to the underlying writer.
	if tw.flushCount < 2 {
		t.Errorf("expected at least 2 propagated flushes, got %d", tw.flushCount)
	}
	if len(tw.bodyLenAtFlush) == tw.flushCount && tw.flushCount >= 1 {
		assert.True(t, tw.bodyLenAtFlush[0] > 0, "first Flush must commit bytes immediately")
	}

	// Ordering: the final header is committed before any body write, and
	// write events bracket the flush signals.
	kinds := tw.kindSequence()
	firstHeader := -1
	firstWrite := -1
	firstFlush := -1
	for i, k := range kinds {
		if firstHeader == -1 && k == contractEventHeader {
			firstHeader = i
		}
		if firstWrite == -1 && k == contractEventWrite {
			firstWrite = i
		}
		if firstFlush == -1 && k == contractEventFlush {
			firstFlush = i
		}
	}
	assert.True(t, firstHeader >= 0, "header event must be recorded")
	assert.True(t, firstHeader < firstWrite, "headers must be committed before body bytes")
	assert.True(t, firstWrite < firstFlush, "bytes must be written before the Flush signal")

	// The whole recorded stream is a single valid gzip entity despite the
	// multiple Flush boundaries.
	raw := tw.body.Bytes()
	assert.True(t, bytes.HasPrefix(raw, contractGzipMagic()))
	assert.Equal(t, payload, contractGunzip(t, raw))
}

// An explicit Flush commits the negotiation decision even when MinSize is
// configured larger than the entire response; later growth cannot reopen
// the size gate.
func TestContractFlushCommitDoesNotApplyMinSize(t *testing.T) {
	chunk := bytes.Repeat([]byte("c"), 128)
	payload := contractConcat(chunk, chunk)

	tw := &contractOrderWriter{}
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(chunk)
		w.(http.Flusher).Flush()
		_, _ = w.Write(chunk)
		w.(http.Flusher).Flush()
	})
	serveContract(t, tw, contractRequest(http.MethodGet, "gzip"),
		[]option{MinSize(1 << 20)}, handler)

	headers := tw.headerEvents()
	if assert.Len(t, headers, 1) {
		assert.Equal(t, "gzip", headers[0].header.Get(contentEncoding))
	}
	assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
}

// ---------------------------------------------------------------------------
// Contract 3: the decision at Flush uses the Content-Type known at that
// moment and is locked afterwards, even if the handler rewrites the type.
// ---------------------------------------------------------------------------

func TestContractContentTypeDeclaredThenRewritten(t *testing.T) {
	first := []byte("<html><body>small</body></html>")
	later := bytes.Repeat([]byte("x"), 3000)
	payload := contractConcat(first, later)

	t.Run("eligible type at flush stays gzip after rewrite", func(t *testing.T) {
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set(contentType, "text/plain; charset=utf-8")
			_, _ = w.Write(first)
			w.(http.Flusher).Flush()

			// Rewriting the type after the commit must not switch the encoding.
			w.Header().Set(contentType, "application/json")
			_, _ = w.Write(later)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1, "header committed once") {
			// The committed snapshot keeps the type known at the Flush decision.
			assert.Equal(t, "text/plain; charset=utf-8", headers[0].header.Get(contentType))
			assert.Equal(t, "gzip", headers[0].header.Get(contentEncoding))
		}
		assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
	})

	t.Run("ineligible type at flush locks plain despite later match", func(t *testing.T) {
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set(contentType, "text/plain")
			_, _ = w.Write(first)
			w.(http.Flusher).Flush()

			// The rewritten type now matches the allowlist, but the decision
			// was already locked to plain.
			w.Header().Set(contentType, "application/json")
			_, _ = w.Write(later)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"),
			[]option{ContentTypes([]string{"application/json"})}, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1, "header committed once") {
			assert.Empty(t, headers[0].header.Get(contentEncoding))
			assert.Equal(t, "text/plain", headers[0].header.Get(contentType))
		}
		// Raw entity, exactly the concatenated writes.
		assert.Equal(t, payload, tw.body.Bytes())
		assert.False(t, bytes.HasPrefix(tw.body.Bytes(), contractGzipMagic()))
	})
}

// ---------------------------------------------------------------------------
// Contract 4: nested wrapping composes. Two gzip middlewares around a custom
// flushing writer: the inner layer owns the gzip decision and the outer
// layer recognizes the existing Content-Encoding and passes the gzip bytes
// through untouched. Flush propagation reaches the outermost custom writer.
// ---------------------------------------------------------------------------

func TestContractNestedGzipWrapping(t *testing.T) {
	payload := bytes.Repeat([]byte("n"), 5000)

	tw := &contractOrderWriter{}
	decorated := &contractFlushDecorator{contractOrderWriter: tw}

	inner := GzipHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set(contentType, "text/plain")
		_, _ = w.Write(payload[:100])
		w.(http.Flusher).Flush()
		_, _ = w.Write(payload[100:])
		w.(http.Flusher).Flush()
	}))
	outer := GzipHandler(inner)

	outer.ServeHTTP(decorated, contractRequest(http.MethodGet, "gzip"))

	if decorated.flushCalls < 2 {
		t.Errorf("expected Flush to propagate through nested writers at least twice, got %d", decorated.flushCalls)
	}

	headers := tw.headerEvents()
	if assert.Len(t, headers, 1, "outer wrapper commits the final header once") {
		assert.Equal(t, "gzip", headers[0].header.Get(contentEncoding))
		assert.Equal(t, "text/plain", headers[0].header.Get(contentType))
	}
	assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
}

// A CloseNotifier-capable underlying writer still yields a response writer
// exposing both optional interfaces to the handler.
func TestContractOptionalInterfacesRemainAvailable(t *testing.T) {
	tw := &contractOrderWriter{}
	cn := &contractCloseNotifyWriter{contractOrderWriter: tw, notify: make(chan bool)}

	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, okFlusher := w.(http.Flusher)
		assert.True(t, okFlusher, "wrapped writer must implement http.Flusher")
		_, okCloseNotifier := w.(http.CloseNotifier)
		assert.True(t, okCloseNotifier, "wrapped writer must implement http.CloseNotifier when underlying does")
		w.(http.Flusher).Flush()
	})
	serveContract(t, cn, contractRequest(http.MethodGet, "gzip"), nil, handler)
	assert.Equal(t, 1, tw.flushCount)
}

// ---------------------------------------------------------------------------
// Contract 5: 103 Early Hints is informational only.
// ---------------------------------------------------------------------------

func TestContractEarlyHintsAreNotFinalStatus(t *testing.T) {
	t.Run("direct writer forwards 103 without creating gzip", func(t *testing.T) {
		tw := &contractOrderWriter{}
		gw := &GzipResponseWriter{
			ResponseWriter:       tw,
			index:                poolIndex(gzip.DefaultCompression),
			minSize:              DefaultMinSize,
			method:               http.MethodGet,
			acceptEncodingHeader: "gzip",
		}

		gw.WriteHeader(contractStatusEarlyHints) // 103
		assert.Equal(t, []int{contractStatusEarlyHints}, tw.infoCodes)
		assert.Len(t, tw.headerEvents(), 1)
		assert.Nil(t, gw.gw, "103 must not create the gzip stream")
		assert.Equal(t, 0, gw.code, "103 must not be stored as the final status")
		assert.False(t, gw.headerSent)

		gw.WriteHeader(http.StatusOK)
		payload := bytes.Repeat([]byte("e"), 3000)
		_, err := gw.Write(payload)
		assert.NoError(t, err)
		assert.NoError(t, gw.Close())

		assert.Equal(t, []int{103, 200}, tw.headerCodes())
		assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
	})

	t.Run("through middleware order records 103 before final 200", func(t *testing.T) {
		tw := &contractOrderWriter{}
		payload := bytes.Repeat([]byte("h"), 2000)
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Link", `</style.css>; rel=preload; as=style`)
			w.WriteHeader(contractStatusEarlyHints)
			w.WriteHeader(http.StatusOK)
			w.Header().Set(contentType, "text/plain")
			_, _ = w.Write(payload[:500])
			w.(http.Flusher).Flush()
			_, _ = w.Write(payload[500:])
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

		assert.Equal(t, []int{103, 200}, tw.headerCodes())
		if len(tw.events) > 0 {
			assert.Equal(t, contractEventHeader, tw.events[0].kind)
			assert.Equal(t, 103, tw.events[0].code)
		}
		last := tw.headerEvents()[len(tw.headerEvents())-1]
		assert.Equal(t, 200, last.code)
		assert.Equal(t, "gzip", last.header.Get(contentEncoding))
		assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
	})
}

// ---------------------------------------------------------------------------
// Contract 6: HEAD, 204 and 304 never emit a gzip stream or footer.
// ---------------------------------------------------------------------------

func TestContractHead204And304AreNotCompressed(t *testing.T) {
	t.Run("HEAD serves raw entity", func(t *testing.T) {
		payload := bytes.Repeat([]byte("head"), 2000)
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set(contentType, "text/plain")
			_, _ = w.Write(payload)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodHead, "gzip"), nil, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1) {
			assert.Equal(t, http.StatusOK, headers[0].code)
			assert.Empty(t, headers[0].header.Get(contentEncoding))
		}
		assert.Equal(t, payload, tw.body.Bytes())
		assert.False(t, bytes.HasPrefix(tw.body.Bytes(), contractGzipMagic()))
	})

	for _, code := range []int{http.StatusNoContent, http.StatusNotModified} {
		code := code
		t.Run(http.StatusText(code), func(t *testing.T) {
			tw := &contractOrderWriter{}
			handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if code == http.StatusNotModified {
					// Mirror the historical edge: a large declared length and
					// an empty write after the 304.
					w.Header().Set(contentLength, "15000")
				}
				w.WriteHeader(code)
				_, _ = w.Write(nil)
				w.(http.Flusher).Flush()
			})
			serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

			headers := tw.headerEvents()
			if assert.Len(t, headers, 1) {
				assert.Equal(t, code, headers[0].code)
				assert.Empty(t, headers[0].header.Get(contentEncoding),
					"status %d must not advertise gzip", code)
			}
			assert.Empty(t, tw.body.Bytes(), "status %d must have no body bytes", code)
			if tw.flushCount < 1 {
				t.Errorf("status %d: expected at least one propagated Flush", code)
			}
		})
	}

	t.Run("304 with stray bytes stays plain", func(t *testing.T) {
		payload := []byte("not modified body should never be gzipped")
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusNotModified)
			_, _ = w.Write(payload)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1) {
			assert.Equal(t, 304, headers[0].code)
			assert.Empty(t, headers[0].header.Get(contentEncoding))
		}
		assert.Equal(t, payload, tw.body.Bytes())
	})
}

// ---------------------------------------------------------------------------
// Contract 7: Flush with no data still commits the final headers promptly.
// ---------------------------------------------------------------------------

func TestContractFlushWithoutDataCommitsHeaders(t *testing.T) {
	t.Run("flush only after explicit status", func(t *testing.T) {
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusAccepted)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1) {
			assert.Equal(t, http.StatusAccepted, headers[0].code)
		}
		assert.Equal(t, 1, tw.flushCount)
		assert.Empty(t, tw.body.Bytes())
	})

	t.Run("flush before writes still produces valid gzip entity", func(t *testing.T) {
		payload := bytes.Repeat([]byte("q"), 3000)
		tw := &contractOrderWriter{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusNotFound)
			w.(http.Flusher).Flush()
			_, _ = w.Write(payload)
			w.(http.Flusher).Flush()
		})
		serveContract(t, tw, contractRequest(http.MethodGet, "gzip"), nil, handler)

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1) {
			assert.Equal(t, http.StatusNotFound, headers[0].code)
			assert.Equal(t, "gzip", headers[0].header.Get(contentEncoding))
		}
		assert.Equal(t, payload, contractGunzip(t, tw.body.Bytes()))
	})
}

// ---------------------------------------------------------------------------
// Contract 8: Accept-Encoding negotiation gates the wrapper; a direct
// writer honoring a q=0 header commits plain on Flush.
// ---------------------------------------------------------------------------

func TestContractAcceptEncodingGate(t *testing.T) {
	payload := []byte("plain because gzip is not accepted")

	for _, ae := range []string{"", "gzip;q=0"} {
		ae := ae
		t.Run("middleware bypass for Accept-Encoding="+ae, func(t *testing.T) {
			tw := &contractOrderWriter{}
			handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				_, _ = w.Write(payload)
				w.(http.Flusher).Flush()
			})
			serveContract(t, tw, contractRequest(http.MethodGet, ae), nil, handler)
			assert.Equal(t, payload, tw.body.Bytes())
			assert.Equal(t, 1, tw.flushCount)
			assert.Empty(t, tw.headerEvents(), "raw writer must not get a synthetic header commit")
		})
	}

	t.Run("direct writer respects q=0 at flush", func(t *testing.T) {
		tw := &contractOrderWriter{}
		gw := &GzipResponseWriter{
			ResponseWriter:       tw,
			index:                poolIndex(gzip.DefaultCompression),
			minSize:              10,
			method:               http.MethodGet,
			acceptEncodingHeader: "gzip;q=0",
		}
		_, err := gw.Write([]byte("abc"))
		assert.NoError(t, err)
		gw.Flush()
		assert.NoError(t, gw.Close())

		headers := tw.headerEvents()
		if assert.Len(t, headers, 1) {
			assert.Empty(t, headers[0].header.Get(contentEncoding))
		}
		assert.Equal(t, []byte("abc"), tw.body.Bytes())
	})
}

// ---------------------------------------------------------------------------
// Contract 9: pool hygiene after failures in Write/Flush/Close; the next
// request through the same wrapper must not inherit error state.
// ---------------------------------------------------------------------------

var errContractUnderlyingFailure = errors.New("contract: underlying writer failure")

func TestContractPoolReturnedAndReusableAfterFailure(t *testing.T) {
	level := gzip.BestSpeed
	index := poolIndex(level)
	// Start from a known-empty pool for this level.
	addLevelPool(level)

	wrapper, err := GzipHandlerWithOpts(CompressionLevel(level), MinSize(1))
	if !assert.NoError(t, err) {
		return
	}
	req := contractRequest(http.MethodGet, "gzip")
	payload := bytes.Repeat([]byte("f"), 8192)

	// First request: every underlying Write fails (this is reached via the
	// body Write, the Flush sync flush and/or the Close footer).
	bad := &contractOrderWriter{
		writeErrorForCall: func(call int) error { return errContractUnderlyingFailure },
	}
	failingHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(payload)
		w.(http.Flusher).Flush()
	})
	assert.NotPanics(t, func() { wrapper(failingHandler).ServeHTTP(bad, req) })

	// The gzip writer must have been returned to the pool despite the error.
	pooled := gzipWriterPools[index].Get()
	if assert.NotNil(t, pooled, "pooled gzip.Writer must be returned after failure") {
		gzw := pooled.(*gzip.Writer)

		// Reset must clear the sticky error and make the encoder reusable.
		var reused bytes.Buffer
		gzw.Reset(&reused)
		_, err := gzw.Write(payload)
		assert.NoError(t, err)
		assert.NoError(t, gzw.Close())
		assert.Equal(t, payload, contractGunzip(t, reused.Bytes()))
		gzipWriterPools[index].Put(gzw)
	}

	// Second request with a healthy writer through the same wrapper/pool.
	good := &contractOrderWriter{}
	healthyHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(payload[:4096])
		w.(http.Flusher).Flush()
		_, _ = w.Write(payload[4096:])
		w.(http.Flusher).Flush()
	})
	assert.NotPanics(t, func() { wrapper(healthyHandler).ServeHTTP(good, req) })
	assert.Equal(t, payload, contractGunzip(t, good.body.Bytes()),
		"next request must not inherit the failed writer's error state")
}

// A short underlying write without an error is reported as ErrShortWrite by
// startPlain (and the buffer length is captured before clearing).
func TestContractStartPlainDetectsShortWrite(t *testing.T) {
	rec := httptest.NewRecorder()
	w := &GzipResponseWriter{
		ResponseWriter: &contractShortWriter{ResponseWriter: rec, n: 1},
		buf:            []byte("hello"),
	}
	err := w.startPlain()
	assert.Equal(t, io.ErrShortWrite, err)
}

// The writer keeps implementing the optional interfaces it historically
// exposes, including Hijacker and Pusher is covered in gzip_go18_test.go.
func TestContractCompileTimeOptionalInterfaces(t *testing.T) {
	var _ http.ResponseWriter = &GzipResponseWriter{}
	var _ http.Flusher = &GzipResponseWriter{}
	var _ http.Hijacker = &GzipResponseWriter{}
	var _ io.Closer = &GzipResponseWriter{}
	var _ http.Flusher = &GzipResponseWriterWithCloseNotify{&GzipResponseWriter{}}
}
