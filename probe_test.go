package flow

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
)

// replayingBody is a short reader that delivers its content in small chunks, to
// exercise the body spool while a handler reads less than the full request.
type replayingBody struct {
	parts []string
	i     int
	err   error
}

func (b *replayingBody) Read(p []byte) (int, error) {
	if b.i >= len(b.parts) {
		if b.err != nil {
			return 0, b.err
		}
		return 0, io.EOF
	}
	if cap(p) < len(b.parts[b.i]) {
		// Hand back at most one byte at a time.
		p = p[:1]
	}
	n := copy(p, b.parts[b.i])
	if n == len(b.parts[b.i]) {
		b.i++
	} else {
		b.parts[b.i] = b.parts[b.i][n:]
	}
	return n, nil
}

func (b *replayingBody) Close() error { return nil }

func TestProbeBodyReplayAndIsolation(t *testing.T) {
	var (
		firstSaw  string
		secondSaw string
	)

	m := New()

	// /content/:id, where :id collides with the second route's :slug parameter.
	m.ProbeHandlerFunc("/content/:id", func(w *Probe, r *http.Request) error {
		// Read only a prefix of the body before declining.
		p, err := io.ReadAll(io.LimitReader(r.Body, 4))
		if err != nil {
			return err
		}
		firstSaw = string(p)

		// Write a response after reading: none of this may leak.
		w.Header().Set("X-Leak", "first")
		w.WriteHeader(http.StatusTeapot)
		if _, err := w.Write([]byte("first response body")); err != nil {
			t.Fatalf("first write: %v", err)
		}
		return Declined()
	}, "POST")

	m.ProbeHandlerFunc("/content/:slug", func(w *Probe, r *http.Request) error {
		if got := w.Header().Get("X-Leak"); got != "" {
			t.Errorf("header leaked from previous candidate: %q", got)
		}
		if r.PathValue("id") != "" {
			t.Errorf("path parameter leaked: id=%q", r.PathValue("id"))
		}

		body, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		secondSaw = string(body)

		if got := r.PathValue("slug"); got != "abc" {
			t.Errorf("slug: got %q", got)
		}

		w.Header().Set("X-Second", "yes")
		_, err = w.Write([]byte("second response body"))
		w.Accept()
		return err
	}, "POST")

	r := httptest.NewRequest("POST", "/content/abc", &replayingBody{
		parts: []string{"hel", "lo ", "wor", "ld"},
	})
	r.ContentLength = -1 // short/chunked-style body: the whole body is streamed
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if firstSaw != "hell" {
		t.Fatalf("first candidate read %q, want %q", firstSaw, "hell")
	}
	if secondSaw != "hello world" {
		t.Fatalf("second candidate read %q, want %q", secondSaw, "hello world")
	}
	if rr.Code != http.StatusOK {
		t.Fatalf("status: got %d, want 200", rr.Code)
	}
	if got := rr.Header().Get("X-Leak"); got != "" {
		t.Errorf("declined candidate's header leaked: %q", got)
	}
	if got := rr.Header().Get("X-Second"); got != "yes" {
		t.Errorf("accepted candidate's header missing: %q", got)
	}
	if got := rr.Body.String(); got != "second response body" {
		t.Errorf("body: got %q, want %q", got, "second response body")
	}
}

func TestProbeSecondCandidateReadsBodyFirstDeclinedUnread(t *testing.T) {
	// The first candidate declines without touching the body at all; the second
	// must still receive the stream from its start.
	var second []byte

	m := New()
	m.ProbeHandlerFunc("/unread/:a", func(w *Probe, r *http.Request) error {
		w.Write([]byte("ignored"))
		return Declined()
	}, "POST")
	m.ProbeHandlerFunc("/unread/:b", func(w *Probe, r *http.Request) error {
		var err error
		second, err = io.ReadAll(r.Body)
		w.Accept()
		return err
	}, "POST")

	r := httptest.NewRequest("POST", "/unread/x", strings.NewReader("payload"))
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if string(second) != "payload" {
		t.Fatalf("second candidate read %q", second)
	}
	if rr.Code != http.StatusOK {
		t.Fatalf("status: got %d", rr.Code)
	}
}

func TestProbeAcceptedBodyPassesThrough(t *testing.T) {
	// After Accept, body reads should not be recorded (and should behave like
	// the original body). Nothing observable leaks here, but the reader must
	// keep working.
	var after []byte

	m := New()
	m.ProbeHandlerFunc("/pass", func(w *Probe, r *http.Request) error {
		first, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		w.Accept()
		// A second read after Accept should return EOF, as a normal body would.
		rest, err := io.ReadAll(r.Body)
		after = append(first, rest...)
		return err
	}, "POST")

	r := httptest.NewRequest("POST", "/pass", strings.NewReader("abc"))
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if string(after) != "abc" {
		t.Fatalf("body after accept: %q", after)
	}
}

func TestProbeAddsContentLengthOnAccept(t *testing.T) {
	m := New()
	m.ProbeHandlerFunc("/len", func(w *Probe, r *http.Request) error {
		// WriteHeader first, as a JSON encoder might, then write the body.
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte(`{"ok":true}`))
		return nil // no decision: response should be auto-accepted
	}, "GET")

	r := httptest.NewRequest("GET", "/len", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusCreated {
		t.Fatalf("status: got %d", rr.Code)
	}
	if got := rr.Header().Get("Content-Length"); got != "11" {
		t.Errorf("Content-Length: got %q, want 11", got)
	}
	if got := rr.Header().Get("Content-Type"); got != "application/json" {
		t.Errorf("Content-Type: got %q", got)
	}
}

func TestProbeNoDecisionIsError(t *testing.T) {
	m := New()
	m.ProbeHandlerFunc("/nodecision", func(w *Probe, r *http.Request) error {
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/nodecision", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusInternalServerError {
		t.Fatalf("status: got %d, want 500", rr.Code)
	}
}

func TestProbeHandlerDeclinesViaMethod(t *testing.T) {
	var second string

	m := New()
	m.ProbeHandler("/via/:a", http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.(*Probe).Decline()
		if _, err := w.Write([]byte("ignored")); err == nil {
			t.Errorf("expected a write error after Decline")
		}
	}), "GET")
	m.ProbeHandlerFunc("/via/:b", func(w *Probe, r *http.Request) error {
		second = r.PathValue("b")
		w.Write([]byte("ok"))
		w.Accept()
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/via/z", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if second != "z" || rr.Body.String() != "ok" {
		t.Fatalf("second candidate: b=%q body=%q", second, rr.Body.String())
	}
}

func TestProbeGroupMiddlewareIsolation(t *testing.T) {
	var calls []string

	mark := func(name string) func(http.Handler) http.Handler {
		return func(next http.Handler) http.Handler {
			return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				calls = append(calls, name)
				next.ServeHTTP(w, r)
			})
		}
	}

	m := New()
	m.ProbeHandlerFunc("/grouped", func(w *Probe, r *http.Request) error {
		return Declined()
	}, "GET")

	m.Group(func(m *Mux) {
		m.Use(mark("group"))
		m.ProbeHandlerFunc("/grouped", func(w *Probe, r *http.Request) error {
			w.Write([]byte("grouped"))
			w.Accept()
			return nil
		}, "GET")
	})

	r := httptest.NewRequest("GET", "/grouped", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if len(calls) != 1 || calls[0] != "group" {
		t.Fatalf("middleware calls: %v", calls)
	}
	if rr.Body.String() != "grouped" {
		t.Fatalf("body: %q", rr.Body.String())
	}
}

// hijackRecorder is a real net/http ResponseWriter that supports hijacking, so
// the rejection can be tested against a writer that actually implements
// http.Hijacker.
type hijackRecorder struct {
	header http.Header
	code   int
	hijack bool
}

func (h *hijackRecorder) Header() http.Header {
	if h.header == nil {
		h.header = http.Header{}
	}
	return h.header
}

func (h *hijackRecorder) Write(b []byte) (int, error) { return len(b), nil }

func (h *hijackRecorder) WriteHeader(code int) { h.code = code }

func (h *hijackRecorder) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	h.hijack = true
	return nil, nil, errors.New("should not be called")
}

func TestProbeHijackRejectedWithRealHijacker(t *testing.T) {
	var handlerErr error

	m := New()
	m.ProbeHandlerFunc("/hijack2", func(w *Probe, r *http.Request) error {
		_, _, handlerErr = w.Hijack()
		return Declined()
	}, "GET")

	hw := &hijackRecorder{}
	r := httptest.NewRequest("GET", "/hijack2", nil)
	m.ServeHTTP(hw, r)

	if !errors.Is(handlerErr, ErrProbeUnsupported) {
		t.Fatalf("Hijack: got %v", handlerErr)
	}
	if hw.hijack {
		t.Errorf("underlying Hijack was called during probing")
	}
	if hw.code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", hw.code)
	}
}

func TestProbeAllDeclineFallsThroughToNotFound(t *testing.T) {
	calls := 0

	m := New()
	m.NotFound = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusNotFound)
		io.WriteString(w, "custom not found")
	})

	for _, pattern := range []string{"/thing/:a", "/thing/:b"} {
		m.ProbeHandlerFunc(pattern, func(w *Probe, r *http.Request) error {
			calls++
			w.Header().Set("X-Declined", "yes")
			w.WriteHeader(http.StatusCreated)
			w.Write([]byte("buffered"))
			return Declined()
		}, "GET")
	}

	r := httptest.NewRequest("GET", "/thing/x", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if calls != 2 {
		t.Fatalf("calls: got %d, want 2", calls)
	}
	if rr.Code != http.StatusNotFound {
		t.Fatalf("status: got %d, want 404", rr.Code)
	}
	if rr.Header().Get("X-Declined") != "" {
		t.Errorf("declined response leaked headers on fallthrough")
	}
	if rr.Body.String() != "custom not found" {
		t.Errorf("body: got %q", rr.Body.String())
	}
}

func TestProbeOrdinaryRouteWins(t *testing.T) {
	probeCalls := 0

	m := New()
	m.HandleFunc("/exact", func(w http.ResponseWriter, r *http.Request) {
		w.Write([]byte("ordinary"))
	}, "GET")
	m.ProbeHandlerFunc("/exact", func(w *Probe, r *http.Request) error {
		probeCalls++
		return Declined()
	}, "GET")

	r := httptest.NewRequest("GET", "/exact", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if probeCalls != 0 {
		t.Errorf("probe route ran despite an ordinary route matching")
	}
	if rr.Body.String() != "ordinary" {
		t.Errorf("body: got %q", rr.Body.String())
	}
}

func TestProbeFlushRejected(t *testing.T) {
	var gotErr error

	m := New()
	m.ProbeHandlerFunc("/flush", func(w *Probe, r *http.Request) error {
		w.WriteHeader(http.StatusOK)
		if _, err := w.Write([]byte("partial")); err != nil {
			t.Fatalf("write: %v", err)
		}
		gotErr = w.FlushError()
		return errors.New("handler saw flush rejected")
	}, "GET")

	r := httptest.NewRequest("GET", "/flush", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(gotErr, ErrProbeUnsupported) {
		t.Fatalf("FlushError: got %v, want ErrProbeUnsupported", gotErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
	if strings.Contains(rr.Body.String(), "partial") {
		t.Errorf("buffered body leaked after aborted probe: %q", rr.Body.String())
	}
}

func TestProbeFlushViaResponseController(t *testing.T) {
	var gotErr error

	m := New()
	m.ProbeHandlerFunc("/flush", func(w *Probe, r *http.Request) error {
		gotErr = http.NewResponseController(w).Flush()
		return Declined()
	}, "GET")

	r := httptest.NewRequest("GET", "/flush", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(gotErr, ErrProbeUnsupported) {
		t.Fatalf("ResponseController.Flush: got %v, want ErrProbeUnsupported", gotErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
}

func TestProbeHijackRejected(t *testing.T) {
	var gotErr error

	m := New()
	m.ProbeHandlerFunc("/hijack", func(w *Probe, r *http.Request) error {
		_, _, gotErr = w.Hijack()
		return Declined()
	}, "GET")

	r := httptest.NewRequest("GET", "/hijack", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(gotErr, ErrProbeUnsupported) {
		t.Fatalf("Hijack: got %v, want ErrProbeUnsupported", gotErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
}

func TestProbeCancelDuringRead(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	// ctxBody blocks after delivering its first chunk until the context is
	// cancelled, then reports the cancellation.
	body := &cancellingBody{ctx: ctx, chunk: "a"}

	var handlerErr error
	m := New()
	m.ProbeHandlerFunc("/cancel", func(w *Probe, r *http.Request) error {
		if _, err := io.ReadAll(r.Body); err != nil {
			handlerErr = err
			return err
		}
		t.Fatalf("expected the cancelled read to fail")
		return nil
	}, "POST")

	r := httptest.NewRequest("POST", "/cancel", body).WithContext(ctx)
	cancel() // cancel while the handler is about to read

	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(handlerErr, context.Canceled) {
		t.Fatalf("read error: got %v, want context.Canceled", handlerErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
}

type cancellingBody struct {
	ctx   context.Context
	chunk string
	done  bool
}

func (b *cancellingBody) Read(p []byte) (int, error) {
	if !b.done && b.chunk != "" {
		b.done = true
		n := copy(p, b.chunk)
		b.chunk = b.chunk[n:]
		return n, nil
	}
	<-b.ctx.Done()
	return 0, b.ctx.Err()
}

func (b *cancellingBody) Close() error { return nil }

func TestProbeMiddlewareContextPerCandidate(t *testing.T) {
	type ctxKey string
	const first, second ctxKey = "first", "second"

	var values []string

	m := New()
	m.Use(func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			r = r.WithContext(context.WithValue(r.Context(), first, "1"))
			next.ServeHTTP(w, r)
		})
	})

	m.ProbeHandlerFunc("/ctx/:id", func(w *Probe, r *http.Request) error {
		values = append(values, fmt.Sprintf("%v/%v", r.Context().Value(first), r.Context().Value(second)))
		return Declined()
	}, "POST")

	m.Use(func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			r = r.WithContext(context.WithValue(r.Context(), second, "2"))
			next.ServeHTTP(w, r)
		})
	})

	m.ProbeHandlerFunc("/ctx/:slug", func(w *Probe, r *http.Request) error {
		values = append(values, fmt.Sprintf("%v/%v", r.Context().Value(first), r.Context().Value(second)))
		w.Accept()
		return nil
	}, "POST")

	r := httptest.NewRequest("POST", "/ctx/x", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if len(values) != 2 {
		t.Fatalf("candidates run: %d", len(values))
	}
	if values[0] != "1/<nil>" {
		t.Errorf("first candidate context: %q", values[0])
	}
	if values[1] != "1/2" {
		t.Errorf("second candidate saw stale or missing middleware context: %q", values[1])
	}
}

func TestProbeFromContextWithWrappedWriter(t *testing.T) {
	// Middleware that wraps the ResponseWriter: the handler can no longer assert
	// w.(*Probe), but ProbeFromContext still finds the Probe.
	m := New()
	m.Use(func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			next.ServeHTTP(struct{ http.ResponseWriter }{w}, r)
		})
	})
	m.ProbeHandlerFunc("/wrapped", func(w *Probe, r *http.Request) error {
		if ProbeFromContext(r) != w {
			t.Errorf("ProbeFromContext did not return the active Probe")
		}
		w.Accept()
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/wrapped", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusOK {
		t.Fatalf("status: got %d", rr.Code)
	}
}

func TestProbeWildcard(t *testing.T) {
	var got string

	m := New()
	m.ProbeHandlerFunc("/files/...", func(w *Probe, r *http.Request) error {
		got = r.PathValue("...")
		w.Write([]byte("file"))
		w.Accept()
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/files/a/b.txt", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if got != "a/b.txt" {
		t.Fatalf("wildcard: %q", got)
	}
	if rr.Code != http.StatusOK || rr.Body.String() != "file" {
		t.Fatalf("response: %d %q", rr.Code, rr.Body.String())
	}
}

func TestProbeTempFilesCleanedUp(t *testing.T) {
	dir := t.TempDir()

	m := New()
	m.ProbeTempDir = dir
	m.ProbeMemoryLimit = 4 // force both request and response to spill
	m.ProbeDiskLimit = 1024

	m.ProbeHandlerFunc("/tmp", func(w *Probe, r *http.Request) error {
		body, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		w.Write(append([]byte("response-"), body...))
		w.Accept()
		return nil
	}, "POST")

	r := httptest.NewRequest("POST", "/tmp", strings.NewReader("0123456789"))
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusOK {
		t.Fatalf("status: got %d", rr.Code)
	}
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 0 {
		t.Fatalf("temp files left behind: %v", entries)
	}
}

func TestProbeBodyChunkedReadsWithinBudget(t *testing.T) {
	// A body larger than the memory limit must spill to disk and replay intact;
	// reads are made in chunks that fit, so no ErrProbeTooLarge is expected.
	m := New()
	m.ProbeMemoryLimit = 10
	m.ProbeDiskLimit = 1 << 30

	var handlerErr error
	var got []byte
	m.ProbeHandlerFunc("/capbody", func(w *Probe, r *http.Request) error {
		got, handlerErr = io.ReadAll(r.Body)
		w.Write(got)
		w.Accept()
		return nil
	}, "POST")

	body := strings.Repeat("z", 32)
	r := httptest.NewRequest("POST", "/capbody", strings.NewReader(body))
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if handlerErr != nil {
		t.Fatalf("read error: %v", handlerErr)
	}
	if rr.Code != http.StatusOK || rr.Body.String() != body {
		t.Fatalf("response: %d %q", rr.Code, rr.Body.String())
	}
}

func TestProbeInterfaceMethods(t *testing.T) {
	m := New()
	m.ProbeHandlerFunc("/iface", func(w *Probe, r *http.Request) error {
		if _, ok := any(w).(http.Flusher); !ok {
			t.Errorf("Probe lacks http.Flusher")
		}
		if _, ok := any(w).(http.Hijacker); !ok {
			t.Errorf("Probe lacks http.Hijacker")
		}
		if _, ok := any(w).(http.Pusher); !ok {
			t.Errorf("Probe lacks http.Pusher")
		}
		if w.Unwrap() == nil {
			t.Errorf("Unwrap returned nil")
		}

		// Push is also irreversible and must be rejected.
		if err := w.Push("/x", nil); !errors.Is(err, ErrProbeUnsupported) {
			t.Errorf("Push: %v", err)
		}
		return errors.New("abort after probing interface methods")
	}, "GET")

	r := httptest.NewRequest("GET", "/iface", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d", rr.Code)
	}
}

func TestProbeNoContentAndNotModifiedOmitContentLength(t *testing.T) {
	for _, status := range []int{http.StatusNoContent, http.StatusNotModified} {
		m := New()
		m.ProbeHandlerFunc("/status", func(w *Probe, r *http.Request) error {
			w.WriteHeader(status)
			w.Accept()
			return nil
		}, "GET")

		r := httptest.NewRequest("GET", "/status", nil)
		rr := httptest.NewRecorder()
		m.ServeHTTP(rr, r)

		if got := rr.Header().Get("Content-Length"); got != "" {
			t.Errorf("status %d: Content-Length %q", status, got)
		}
	}
}

func TestProbeReadFromUsesBudget(t *testing.T) {
	m := New()
	m.ProbeMemoryLimit = 4
	m.ProbeDiskLimit = 4

	var handlerErr error
	m.ProbeHandlerFunc("/readerfrom", func(w *Probe, r *http.Request) error {
		// io.Copy will use Probe.ReadFrom.
		_, handlerErr = io.Copy(w, strings.NewReader(strings.Repeat("r", 16)))
		return handlerErr
	}, "GET")

	r := httptest.NewRequest("GET", "/readerfrom", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(handlerErr, ErrProbeTooLarge) {
		t.Fatalf("io.Copy error: %v", handlerErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d", rr.Code)
	}
}

func TestProbeExistingHeadersPreserved(t *testing.T) {
	m := New()
	m.ProbeHandlerFunc("/headers", func(w *Probe, r *http.Request) error {
		w.Header().Set("X-Next", "yes")
		w.Write([]byte("ok"))
		w.Accept()
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/headers", nil)
	rr := httptest.NewRecorder()
	rr.Header().Set("X-Existing", "kept")
	m.ServeHTTP(rr, r)

	if got := rr.Header().Get("X-Existing"); got != "kept" {
		t.Errorf("pre-existing header was lost: %q", got)
	}
	if got := rr.Header().Get("X-Next"); got != "yes" {
		t.Errorf("handler header missing: %q", got)
	}
}

func TestProbeHandlerAccepts(t *testing.T) {
	var gotID string

	m := New()
	m.ProbeHandler("/item/:id", http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		p := w.(*Probe)
		gotID = r.PathValue("id")
		w.Header().Set("X-Item", gotID)
		w.Write([]byte("item"))
		p.Accept()
		if p.Header().Get("X-Item") != gotID {
			t.Errorf("Header() after Accept should be the underlying header")
		}
	}), "GET")

	r := httptest.NewRequest("GET", "/item/42", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if gotID != "42" {
		t.Fatalf("id: got %q", gotID)
	}
	if rr.Code != http.StatusOK || rr.Body.String() != "item" {
		t.Fatalf("response: %d %q", rr.Code, rr.Body.String())
	}
	if rr.Header().Get("X-Item") != "42" {
		t.Fatalf("header: %q", rr.Header().Get("X-Item"))
	}
}

func TestProbeExplicitLargeLimitOverridesDefault(t *testing.T) {
	// A response larger than the default memory limit but explicitly allowed a
	// larger limit must succeed.
	m := New()
	m.ProbeMemoryLimit = 128 << 20

	body := strings.Repeat("x", 10<<20)
	m.ProbeHandlerFunc("/large", func(w *Probe, r *http.Request) error {
		w.Write([]byte(body))
		w.Accept()
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/large", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusOK || rr.Body.Len() != len(body) {
		t.Fatalf("response: %d len=%d", rr.Code, rr.Body.Len())
	}
}

func TestProbeHijackAllowedAfterAccept(t *testing.T) {
	// Once accepted, Hijack must be forwarded to a writer that supports it.
	m := New()
	m.ProbeHandlerFunc("/hijack3", func(w *Probe, r *http.Request) error {
		w.Accept()
		conn, _, err := w.Hijack()
		if err == nil && conn != nil {
			conn.Close()
		}
		// The recorder does not support hijacking; ErrNotSupported is the
		// correct answer here, not ErrProbeUnsupported.
		if !errors.Is(err, http.ErrNotSupported) {
			t.Errorf("Hijack after Accept: got %v, want http.ErrNotSupported", err)
		}
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/hijack3", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusOK {
		t.Errorf("status: got %d", rr.Code)
	}
}

func TestProbeInterleavedReplayThenAppend(t *testing.T) {
	// The first candidate reads a small prefix (still buffered in memory). The
	// second candidate replays the prefix and then causes more of the body to
	// spill to a temp file while the response also spills. This exercises the
	// shared spool with backward seeks followed by appends.
	var stages []string

	first := make([]byte, 4)
	m := New()
	m.ProbeMemoryLimit = 8
	m.ProbeDiskLimit = 1 << 20

	m.ProbeHandlerFunc("/mix/:a", func(w *Probe, r *http.Request) error {
		if _, err := io.ReadFull(r.Body, first); err != nil {
			return err
		}
		return Declined()
	}, "POST")

	m.ProbeHandlerFunc("/mix/:b", func(w *Probe, r *http.Request) error {
		lead := make([]byte, 4)
		if _, err := io.ReadFull(r.Body, lead); err != nil {
			return err
		}
		stages = append(stages, string(lead))

		rest, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		stages = append(stages, string(rest))

		// A response bigger than the memory limit, so it spills too.
		w.Write([]byte("R:" + strings.Repeat("x", 16)))
		w.Accept()
		return nil
	}, "POST")

	body := "abcdefghijklmnopqrstuvwxyz"
	r := httptest.NewRequest("POST", "/mix/x", strings.NewReader(body))
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusOK {
		t.Fatalf("status: got %d", rr.Code)
	}
	if len(stages) != 2 || stages[0] != "abcd" || stages[1] != body[4:] {
		t.Fatalf("second candidate saw %q", stages)
	}
	if want := "R:" + strings.Repeat("x", 16); rr.Body.String() != want {
		t.Fatalf("response body: %q", rr.Body.String())
	}
}

func TestProbeWrongMethodYields405(t *testing.T) {
	runs := 0

	m := New()
	m.ProbeHandlerFunc("/probe", func(w *Probe, r *http.Request) error {
		runs++
		return Declined()
	}, "POST")

	r := httptest.NewRequest("GET", "/probe", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if runs != 0 {
		t.Fatalf("handler ran for a non-matching method")
	}
	if rr.Code != http.StatusMethodNotAllowed {
		t.Fatalf("status: got %d, want 405", rr.Code)
	}
	if got := rr.Header().Get("Allow"); got == "" || !strings.Contains(got, "POST") {
		t.Fatalf("Allow header: %q", got)
	}
}

func TestProbeMemorySpillToTempFileAndReplay(t *testing.T) {
	var got []byte

	m := New()
	m.ProbeMemoryLimit = 8
	m.ProbeDiskLimit = 64

	m.ProbeHandlerFunc("/spill", func(w *Probe, r *http.Request) error {
		got, _ = io.ReadAll(r.Body)
		return Declined()
	}, "POST")

	body := strings.NewReader("0123456789abcdef")
	r := httptest.NewRequest("POST", "/spill", body)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	// All candidates declined, so the body was fully buffered; if it spilled to
	// disk it must have been replayed intact. Nothing accepted, so 404.
	if rr.Code != http.StatusNotFound {
		t.Fatalf("status: got %d, want 404", rr.Code)
	}
	if string(got) != "0123456789abcdef" {
		t.Fatalf("body replayed as %q", got)
	}
}

func TestProbeResponseTooLarge(t *testing.T) {
	var handlerErr error

	m := New()
	m.ProbeMemoryLimit = 64
	m.ProbeDiskLimit = 1 // 64 bytes memory + 1 byte disk; the write below cannot fit
	m.ProbeHandlerFunc("/big", func(w *Probe, r *http.Request) error {
		_, handlerErr = w.Write([]byte(strings.Repeat("x", 200)))
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/big", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(handlerErr, ErrProbeTooLarge) {
		t.Fatalf("write error: got %v, want ErrProbeTooLarge", handlerErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
	if strings.Contains(rr.Body.String(), "xxx") {
		t.Errorf("oversized buffered body leaked")
	}
}

func TestProbeRequestBodyTooLarge(t *testing.T) {
	m := New()
	m.ProbeMemoryLimit = 8
	m.ProbeDiskLimit = 8

	var handlerErr error
	m.ProbeHandlerFunc("/bigbody", func(w *Probe, r *http.Request) error {
		_, handlerErr = io.ReadAll(r.Body)
		return nil
	}, "POST")

	body := strings.NewReader(strings.Repeat("y", 100))
	r := httptest.NewRequest("POST", "/bigbody", body)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if !errors.Is(handlerErr, ErrProbeTooLarge) {
		t.Fatalf("read error: got %v, want ErrProbeTooLarge", handlerErr)
	}
	if rr.Code != http.StatusInternalServerError {
		t.Errorf("status: got %d, want 500", rr.Code)
	}
}

func TestProbeAcceptRemovesRestriction(t *testing.T) {
	var flusher http.Flusher

	m := New()
	m.ProbeHandlerFunc("/accept", func(w *Probe, r *http.Request) error {
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte("a"))
		w.Accept()
		flusher = w
		if r.PathValue("name") != "" {
			t.Errorf("unexpected path value")
		}
		return nil
	}, "GET")

	r := httptest.NewRequest("GET", "/accept", nil)
	rr := httptest.NewRecorder()
	m.ServeHTTP(rr, r)

	if rr.Code != http.StatusCreated {
		t.Errorf("status: got %d, want 201", rr.Code)
	}
	if rr.Body.String() != "a" {
		t.Errorf("body: got %q", rr.Body.String())
	}
	if _, ok := flusher.(http.Flusher); !ok {
		t.Fatalf("Probe does not implement http.Flusher")
	}

	// Flush after Accept should be forwarded, not rejected. httptest.ResponseRecorder
	// implements Flusher.
	rr2 := httptest.NewRecorder()
	m.ProbeHandlerFunc("/accept2", func(w *Probe, r *http.Request) error {
		w.Accept()
		return w.FlushError()
	}, "GET")
	r2 := httptest.NewRequest("GET", "/accept2", nil)
	m.ServeHTTP(rr2, r2)
	if rr2.Code != http.StatusOK {
		t.Errorf("flush after accept: status %d", rr2.Code)
	}
}

// ExampleMux_ProbeHandlerFunc demonstrates content negotiation driven by
// Content-Type: candidates are tried in order and the first one that accepts
// handles the request.
func ExampleMux_ProbeHandlerFunc() {
	mux := New()

	// Candidate 1 only accepts JSON. It reads the body first (as a real JSON
	// handler would), then declines, leaving the body to be replayed.
	mux.ProbeHandlerFunc("/payload", func(w *Probe, r *http.Request) error {
		body, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		if r.Header.Get("Content-Type") != "application/json" {
			return Declined()
		}
		w.Write([]byte(`{"decoded":"json",` + strings.TrimSpace(string(body)) + `}`))
		w.Accept()
		return nil
	}, "POST")

	// Candidate 2 only accepts form-encoded bodies. It re-reads the same body
	// from the start thanks to probe replay.
	mux.ProbeHandlerFunc("/payload", func(w *Probe, r *http.Request) error {
		if !strings.HasPrefix(r.Header.Get("Content-Type"), "application/x-www-form-urlencoded") {
			return Declined()
		}
		if err := r.ParseForm(); err != nil {
			return err
		}
		w.Write([]byte("decoded:" + r.PostForm.Get("name")))
		w.Accept()
		return nil
	}, "POST")

	req := httptest.NewRequest("POST", "/payload", strings.NewReader("name=flow"))
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)

	fmt.Println(rec.Body.String())
	// Output: decoded:flow
}
