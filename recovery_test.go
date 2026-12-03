package handlers

import (
	"bufio"
	"bytes"
	"compress/gzip"
	"io"
	"log"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestRecoveryLoggerWithDefaultOptions(t *testing.T) {
	var buf bytes.Buffer
	log.SetOutput(&buf)

	handler := RecoveryHandler()
	handlerFunc := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic("Unexpected error!")
	})

	recovery := handler(handlerFunc)
	recovery.ServeHTTP(httptest.NewRecorder(), newRequest(http.MethodGet, "/subdir/asdf"))

	if !strings.Contains(buf.String(), "Unexpected error!") {
		t.Fatalf("Got log %#v, wanted substring %#v", buf.String(), "Unexpected error!")
	}
}

func TestRecoveryLoggerWithCustomLogger(t *testing.T) {
	var buf bytes.Buffer
	logger := log.New(&buf, "", log.LstdFlags)

	handlerFunc := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic("Unexpected error!")
	})

	t.Run("Without print stack", func(t *testing.T) {
		handler := RecoveryHandler(RecoveryLogger(logger), PrintRecoveryStack(false))

		recovery := handler(handlerFunc)
		recovery.ServeHTTP(httptest.NewRecorder(), newRequest(http.MethodGet, "/subdir/asdf"))

		if !strings.Contains(buf.String(), "Unexpected error!") {
			t.Fatalf("Got log %#v, wanted substring %#v", buf.String(), "Unexpected error!")
		}
	})

	t.Run("With print stack enabled", func(t *testing.T) {
		handler := RecoveryHandler(RecoveryLogger(logger), PrintRecoveryStack(true))

		recovery := handler(handlerFunc)
		recovery.ServeHTTP(httptest.NewRecorder(), newRequest(http.MethodGet, "/subdir/asdf"))

		if !strings.Contains(buf.String(), "runtime/debug.Stack") {
			t.Fatalf("Got log %#v, wanted substring %#v", buf.String(), "runtime/debug.Stack")
		}
	})
}

// serveRecovering calls h.ServeHTTP and returns whatever panics out of it,
// so tests can assert how RecoveryHandler terminates a response.
func serveRecovering(h http.Handler, w http.ResponseWriter, r *http.Request) (recovered interface{}) {
	defer func() {
		recovered = recover()
	}()
	h.ServeHTTP(w, r)
	return nil
}

// eventRecorder collects RecoveryEvents; the handler under test runs
// synchronously, so no synchronization is needed for recorder-based tests.
type eventRecorder struct {
	events []RecoveryEvent
}

func (er *eventRecorder) option() RecoveryOption {
	return RecoveryEventHandler(func(e RecoveryEvent) {
		er.events = append(er.events, e)
	})
}

func (er *eventRecorder) exactlyOne(t *testing.T) RecoveryEvent {
	t.Helper()
	if len(er.events) != 1 {
		t.Fatalf("Got %d recovery events, wanted exactly 1: %#v", len(er.events), er.events)
	}
	return er.events[0]
}

func TestRecoveryUncommittedPanicWrites500(t *testing.T) {
	er := &eventRecorder{}
	handler := RecoveryHandler(er.option())
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic("boom")
	})

	rec := httptest.NewRecorder()
	if r := serveRecovering(handler(app), rec, newRequest(http.MethodGet, "/")); r != nil {
		t.Fatalf("ServeHTTP re-panicked with %#v for an uncommitted response", r)
	}

	if rec.Code != http.StatusInternalServerError {
		t.Fatalf("Got status %d, wanted %d", rec.Code, http.StatusInternalServerError)
	}
	if rec.Body.Len() != 0 {
		t.Fatalf("Got body %#v, wanted empty default error page", rec.Body.String())
	}

	e := er.exactlyOne(t)
	if e.Value != "boom" {
		t.Errorf("Got event value %#v, wanted %#v", e.Value, "boom")
	}
	if e.Committed {
		t.Errorf("Got Committed=true, wanted false")
	}
	if e.Status != 0 {
		t.Errorf("Got status %d, wanted 0 (no status committed)", e.Status)
	}
	if e.BytesWritten != 0 {
		t.Errorf("Got %d bytes written, wanted 0", e.BytesWritten)
	}
	if e.Hijacked {
		t.Errorf("Got Hijacked=true, wanted false")
	}
}

func TestRecoveryErrorHandlerRendersErrorPage(t *testing.T) {
	er := &eventRecorder{}
	errorPage := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusInternalServerError)
		_, _ = w.Write([]byte("custom error page"))
	})
	handler := RecoveryHandler(er.option(), RecoveryErrorHandler(errorPage))
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic("boom")
	})

	rec := httptest.NewRecorder()
	if r := serveRecovering(handler(app), rec, newRequest(http.MethodGet, "/")); r != nil {
		t.Fatalf("ServeHTTP re-panicked with %#v for an uncommitted response", r)
	}

	if rec.Code != http.StatusInternalServerError {
		t.Fatalf("Got status %d, wanted %d", rec.Code, http.StatusInternalServerError)
	}
	if rec.Body.String() != "custom error page" {
		t.Fatalf("Got body %#v, wanted %#v", rec.Body.String(), "custom error page")
	}
	if e := er.exactlyOne(t); e.Committed {
		t.Errorf("Got Committed=true, wanted false")
	}
}

func TestRecoveryDoesNotLogRequestBody(t *testing.T) {
	var buf bytes.Buffer
	logger := log.New(&buf, "", 0)

	handler := RecoveryHandler(RecoveryLogger(logger))
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic("boom")
	})

	req, err := http.NewRequest(http.MethodPost, "/", strings.NewReader("secret-request-body"))
	if err != nil {
		t.Fatal(err)
	}
	handler(app).ServeHTTP(httptest.NewRecorder(), req)

	if !strings.Contains(buf.String(), "boom") {
		t.Fatalf("Got log %#v, wanted panic value logged", buf.String())
	}
	if strings.Contains(buf.String(), "secret-request-body") {
		t.Fatalf("Log %#v must not contain the request body", buf.String())
	}
}

// newLocalServer starts an httptest server for h, skipping the test when
// the environment does not allow binding a local port.
func newLocalServer(t *testing.T, h http.Handler) *httptest.Server {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Skipf("local port binding unavailable in this environment: %v", err)
	}
	srv := httptest.NewUnstartedServer(h)
	_ = srv.Listener.Close()
	srv.Listener = ln
	srv.Start()
	t.Cleanup(srv.Close)
	return srv
}

// TestRecoveryPanicAfterEarlyHints covers a panic after an informational
// (103 Early Hints) status: the response is not committed yet, so the error
// page must still be delivered with a 500 status. Uses a real server because
// 1xx handling is a property of the wire protocol.
func TestRecoveryPanicAfterEarlyHints(t *testing.T) {
	events := make(chan RecoveryEvent, 1)
	errorPage := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusInternalServerError)
		_, _ = w.Write([]byte("early hints error page"))
	})
	handler := RecoveryHandler(
		RecoveryEventHandler(func(e RecoveryEvent) { events <- e }),
		RecoveryErrorHandler(errorPage),
	)
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusEarlyHints)
		panic("boom")
	})

	srv := newLocalServer(t, handler(app))

	resp, err := srv.Client().Get(srv.URL)
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusInternalServerError {
		t.Fatalf("Got status %d, wanted %d", resp.StatusCode, http.StatusInternalServerError)
	}
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		t.Fatalf("ReadAll: %v", err)
	}
	if string(body) != "early hints error page" {
		t.Fatalf("Got body %#v, wanted %#v", string(body), "early hints error page")
	}

	e := <-events
	if e.Committed {
		t.Errorf("Got Committed=true after a 103 status, wanted false")
	}
	if e.Status != 0 {
		t.Errorf("Got committed status %d, wanted 0 (103 is informational)", e.Status)
	}
}

// TestRecoveryPanicAfterPartialWrite covers a panic after the response was
// committed by a 200 status and body bytes: no error page may be appended,
// the event must report the committed state, and the response is aborted
// with http.ErrAbortHandler.
func TestRecoveryPanicAfterPartialWrite(t *testing.T) {
	er := &eventRecorder{}
	handler := RecoveryHandler(er.option(), RecoveryErrorHandler(http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusInternalServerError)
		_, _ = w.Write([]byte("ERROR PAGE"))
	})))
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		_, _ = w.Write([]byte("partial"))
		panic("boom")
	})

	rec := httptest.NewRecorder()
	if r := serveRecovering(handler(app), rec, newRequest(http.MethodGet, "/")); r != http.ErrAbortHandler {
		t.Fatalf("Got re-panic %#v, wanted http.ErrAbortHandler", r)
	}

	if rec.Code != http.StatusOK {
		t.Fatalf("Got status %d, wanted %d (already committed)", rec.Code, http.StatusOK)
	}
	if rec.Body.String() != "partial" {
		t.Fatalf("Got body %#v, wanted %#v: no error page may be appended", rec.Body.String(), "partial")
	}

	e := er.exactlyOne(t)
	if !e.Committed {
		t.Errorf("Got Committed=false, wanted true")
	}
	if e.Status != http.StatusOK {
		t.Errorf("Got committed status %d, wanted %d", e.Status, http.StatusOK)
	}
	if e.BytesWritten != len("partial") {
		t.Errorf("Got %d bytes written, wanted %d", e.BytesWritten, len("partial"))
	}
}

// TestRecoveryPanicAfterFlush covers a panic after Flush committed the
// response: same rules as a partial write.
func TestRecoveryPanicAfterFlush(t *testing.T) {
	er := &eventRecorder{}
	handler := RecoveryHandler(er.option())
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		_, _ = w.Write([]byte("data"))
		w.(http.Flusher).Flush() //nolint:errcheck // test asserts the interface is preserved
		panic("boom")
	})

	rec := httptest.NewRecorder()
	if r := serveRecovering(handler(app), rec, newRequest(http.MethodGet, "/")); r != http.ErrAbortHandler {
		t.Fatalf("Got re-panic %#v, wanted http.ErrAbortHandler", r)
	}

	if rec.Body.String() != "data" {
		t.Fatalf("Got body %#v, wanted %#v: no error page may be appended", rec.Body.String(), "data")
	}

	e := er.exactlyOne(t)
	if !e.Committed {
		t.Errorf("Got Committed=false after Flush, wanted true")
	}
	if e.Status != http.StatusOK {
		t.Errorf("Got committed status %d, wanted %d", e.Status, http.StatusOK)
	}
	if e.BytesWritten != len("data") {
		t.Errorf("Got %d bytes written, wanted %d", e.BytesWritten, len("data"))
	}
}

// TestRecoveryFlushAbortsResponse verifies over a real connection that a
// flushed-then-panicking response is terminated: the client must see a read
// error instead of a complete-looking truncated body. Deterministic: the
// server closes the connection without the terminating chunk.
func TestRecoveryFlushAbortsResponse(t *testing.T) {
	events := make(chan RecoveryEvent, 1)
	handler := RecoveryHandler(RecoveryEventHandler(func(e RecoveryEvent) { events <- e }))
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		_, _ = w.Write([]byte("chunk1"))
		w.(http.Flusher).Flush() //nolint:errcheck // test asserts the interface is preserved
		panic("boom")
	})

	srv := newLocalServer(t, handler(app))

	resp, err := srv.Client().Get(srv.URL)
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		t.Fatalf("Got status %d, wanted %d (committed before the panic)", resp.StatusCode, http.StatusOK)
	}
	if _, err := io.ReadAll(resp.Body); err == nil {
		t.Fatal("Reading the body of an aborted response must fail, got nil error")
	}

	e := <-events
	if !e.Committed || e.Status != http.StatusOK || e.BytesWritten != len("chunk1") {
		t.Errorf("Got event %#v, wanted committed 200 response with %d bytes", e, len("chunk1"))
	}
}

// TestRecoveryErrAbortHandler ensures a panic with http.ErrAbortHandler
// keeps its original net/http semantics: it propagates as-is, is not logged
// as a recovery event, and no 500 is written.
func TestRecoveryErrAbortHandler(t *testing.T) {
	er := &eventRecorder{}
	handler := RecoveryHandler(er.option())
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		panic(http.ErrAbortHandler)
	})

	rec := httptest.NewRecorder()
	if r := serveRecovering(handler(app), rec, newRequest(http.MethodGet, "/")); r != http.ErrAbortHandler {
		t.Fatalf("Got re-panic %#v, wanted http.ErrAbortHandler", r)
	}

	if len(er.events) != 0 {
		t.Fatalf("Got %d recovery events for http.ErrAbortHandler, wanted 0", len(er.events))
	}
	if rec.Code != http.StatusOK {
		t.Fatalf("Got status %d, wanted %d: ErrAbortHandler must not become a 500", rec.Code, http.StatusOK)
	}
}

// fakeUpgradableWriter implements http.Flusher, http.Hijacker and
// io.ReaderFrom so tests can assert RecoveryHandler preserves the optional
// ResponseWriter interfaces.
type fakeUpgradableWriter struct {
	header      http.Header
	wroteHeader bool
	wrote       bool
	flushed     bool
	hijacked    bool
}

func (f *fakeUpgradableWriter) Header() http.Header { return f.header }
func (f *fakeUpgradableWriter) Write(b []byte) (int, error) {
	f.wrote = true
	return len(b), nil
}
func (f *fakeUpgradableWriter) WriteHeader(int) { f.wroteHeader = true }
func (f *fakeUpgradableWriter) Flush()          { f.flushed = true }
func (f *fakeUpgradableWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	f.hijacked = true
	return nil, nil, nil
}
func (f *fakeUpgradableWriter) ReadFrom(r io.Reader) (int64, error) {
	return io.Copy(io.Discard, r)
}

func TestRecoveryPreservesOptionalInterfaces(t *testing.T) {
	handler := RecoveryHandler()
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		if _, ok := w.(http.Flusher); !ok {
			t.Error("http.Flusher not preserved by RecoveryHandler")
		}
		if _, ok := w.(http.Hijacker); !ok {
			t.Error("http.Hijacker not preserved by RecoveryHandler")
		}
		if _, ok := w.(io.ReaderFrom); !ok {
			t.Error("io.ReaderFrom not preserved by RecoveryHandler")
		}
	})

	fw := &fakeUpgradableWriter{header: http.Header{}}
	handler(app).ServeHTTP(fw, newRequest(http.MethodGet, "/"))
}

// TestRecoveryAfterHijack ensures that once the handler hijacked the
// connection, RecoveryHandler records the event but does not write anything
// to the HTTP writer: the connection belongs to the handler.
func TestRecoveryAfterHijack(t *testing.T) {
	er := &eventRecorder{}
	handler := RecoveryHandler(er.option())
	app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		if _, _, err := w.(http.Hijacker).Hijack(); err != nil { //nolint:errcheck // asserted ok below
			t.Fatalf("Hijack: %v", err)
		}
		panic("boom")
	})

	fw := &fakeUpgradableWriter{header: http.Header{}}
	if r := serveRecovering(handler(app), fw, newRequest(http.MethodGet, "/")); r != nil {
		t.Fatalf("ServeHTTP re-panicked with %#v for a hijacked connection", r)
	}

	if !fw.hijacked {
		t.Fatal("Connection was not hijacked")
	}
	if fw.wroteHeader || fw.wrote {
		t.Fatal("RecoveryHandler wrote to the HTTP writer of a hijacked connection")
	}

	e := er.exactlyOne(t)
	if !e.Hijacked {
		t.Errorf("Got Hijacked=false, wanted true")
	}
	if e.Committed {
		t.Errorf("Got Committed=true, wanted false (hijack is reported separately)")
	}
}

// gunzipString decodes a gzip-compressed body.
func gunzipString(t *testing.T, b []byte) string {
	t.Helper()
	r, err := gzip.NewReader(bytes.NewReader(b))
	if err != nil {
		t.Fatalf("gzip.NewReader: %v (body is not a valid gzip stream)", err)
	}
	defer r.Close()
	out, err := io.ReadAll(r)
	if err != nil {
		t.Fatalf("gunzip: %v", err)
	}
	return string(out)
}

// TestRecoveryWithCompressAndLogging checks that the recovery event and the
// client-visible response stay consistent no matter how RecoveryHandler is
// nested with LoggingHandler and CompressHandler. In particular the client
// must never receive a (complete) gzip stream with a plaintext error page
// appended.
func TestRecoveryWithCompressAndLogging(t *testing.T) {
	errorPage := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusInternalServerError)
		_, _ = w.Write([]byte("ERROR PAGE"))
	})

	build := func(order string, app http.Handler, er *eventRecorder, logBuf *bytes.Buffer) http.Handler {
		recovery := RecoveryHandler(er.option(), RecoveryErrorHandler(errorPage))
		switch order {
		case "recovery-inside-compress":
			return LoggingHandler(logBuf, CompressHandler(recovery(app)))
		case "recovery-outside-compress":
			return LoggingHandler(logBuf, recovery(CompressHandler(app)))
		default:
			t.Fatalf("unknown order %q", order)
			return nil
		}
	}

	orders := []string{"recovery-inside-compress", "recovery-outside-compress"}

	newGzipRequest := func() *http.Request {
		req := newRequest(http.MethodGet, "/")
		req.Header.Set("Accept-Encoding", "gzip")
		return req
	}

	// decodeBody asserts the client received a well-formed body: either
	// plaintext or a single valid gzip stream, never a mixture.
	decodeBody := func(t *testing.T, rec *httptest.ResponseRecorder) string {
		t.Helper()
		if rec.Header().Get("Content-Encoding") == "gzip" {
			return gunzipString(t, rec.Body.Bytes())
		}
		return rec.Body.String()
	}

	for _, order := range orders {
		t.Run(order+"/panic-before-commit", func(t *testing.T) {
			er := &eventRecorder{}
			var logBuf bytes.Buffer
			app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
				panic("boom")
			})

			rec := httptest.NewRecorder()
			h := build(order, app, er, &logBuf)
			if r := serveRecovering(h, rec, newGzipRequest()); r != nil {
				t.Fatalf("ServeHTTP re-panicked with %#v for an uncommitted response", r)
			}

			if rec.Code != http.StatusInternalServerError {
				t.Fatalf("Got status %d, wanted %d", rec.Code, http.StatusInternalServerError)
			}
			if body := decodeBody(t, rec); body != "ERROR PAGE" {
				t.Fatalf("Got decoded body %#v, wanted %#v", body, "ERROR PAGE")
			}

			e := er.exactlyOne(t)
			if e.Committed {
				t.Errorf("Got Committed=true, wanted false")
			}
			if e.Status != 0 || e.BytesWritten != 0 {
				t.Errorf("Got status=%d bytes=%d, wanted 0/0", e.Status, e.BytesWritten)
			}
		})

		t.Run(order+"/panic-after-partial-write", func(t *testing.T) {
			er := &eventRecorder{}
			var logBuf bytes.Buffer
			app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
				_, _ = w.Write([]byte("partial"))
				panic("boom")
			})

			rec := httptest.NewRecorder()
			h := build(order, app, er, &logBuf)
			if r := serveRecovering(h, rec, newGzipRequest()); r != http.ErrAbortHandler {
				t.Fatalf("Got re-panic %#v, wanted http.ErrAbortHandler", r)
			}

			if rec.Code != http.StatusOK {
				t.Fatalf("Got status %d, wanted %d (already committed)", rec.Code, http.StatusOK)
			}
			if body := decodeBody(t, rec); body != "partial" {
				t.Fatalf("Got decoded body %#v, wanted %#v: no plaintext error page may be appended to the stream", body, "partial")
			}

			e := er.exactlyOne(t)
			if !e.Committed {
				t.Errorf("Got Committed=false, wanted true")
			}
			if e.Status != http.StatusOK {
				t.Errorf("Got committed status %d, wanted %d", e.Status, http.StatusOK)
			}
			if e.BytesWritten == 0 {
				t.Errorf("Got 0 bytes written, wanted the partial response to be accounted for")
			}
		})

		t.Run(order+"/panic-after-flush", func(t *testing.T) {
			er := &eventRecorder{}
			var logBuf bytes.Buffer
			app := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
				_, _ = w.Write([]byte("data"))
				w.(http.Flusher).Flush() //nolint:errcheck // test asserts the interface is preserved
				panic("boom")
			})

			rec := httptest.NewRecorder()
			h := build(order, app, er, &logBuf)
			if r := serveRecovering(h, rec, newGzipRequest()); r != http.ErrAbortHandler {
				t.Fatalf("Got re-panic %#v, wanted http.ErrAbortHandler", r)
			}

			if body := decodeBody(t, rec); body != "data" {
				t.Fatalf("Got decoded body %#v, wanted %#v: no plaintext error page may be appended to the stream", body, "data")
			}

			e := er.exactlyOne(t)
			if !e.Committed || e.Status != http.StatusOK {
				t.Errorf("Got Committed=%v Status=%d, wanted true/200", e.Committed, e.Status)
			}
		})
	}
}
