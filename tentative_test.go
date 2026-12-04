package flow

import (
	"context"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

// TestTentativeBodyReplay verifies that a candidate which only partially
// reads the request body does not consume it for the next candidate: every
// candidate reads the identical body from the beginning.
func TestTentativeBodyReplay(t *testing.T) {
	const body = "0123456789ABCDEF"

	m := New()

	var firstRead, secondRead string

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		// Deliberately read just four bytes and decline.
		buf := make([]byte, 4)
		n, err := io.ReadFull(r.Body, buf)
		if err != nil {
			return err
		}
		firstRead = string(buf[:n])
		return Decline
	}, "POST")

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		data, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}
		secondRead = string(data)
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("accepted"))
		return nil
	}, "POST")

	req := httptest.NewRequest("POST", "/items", strings.NewReader(body))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected status 200, got %d", rec.Code)
	}

	if firstRead != body[:4] {
		t.Errorf("first candidate short read: expected %q, got %q", body[:4], firstRead)
	}

	if secondRead != body {
		t.Errorf("second candidate body replay: expected %q, got %q", body, secondRead)
	}

	if rec.Body.String() != "accepted" {
		t.Errorf("expected committed body %q, got %q", "accepted", rec.Body.String())
	}
}

// TestTentativePathParamIsolation registers two matching parameterized
// routes and checks that path values are scoped per candidate and never leak
// onto the shared request or between candidates.
func TestTentativePathParamIsolation(t *testing.T) {
	m := New()

	seen := map[string]string{}

	m.HandleTentative("/posts/:id", func(w http.ResponseWriter, r *http.Request) error {
		seen["first"] = r.PathValue("id")
		return Decline
	}, "GET")

	m.HandleTentative("/posts/:slug", func(w http.ResponseWriter, r *http.Request) error {
		seen["second"] = r.PathValue("slug")
		// The first candidate's parameter must not be visible here.
		if r.PathValue("id") != "" {
			t.Errorf("parameter id leaked between candidates: %q", r.PathValue("id"))
		}
		w.WriteHeader(http.StatusOK)
		return nil
	}, "GET")

	req := httptest.NewRequest("GET", "/posts/hello-world", nil)
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected status 200, got %d", rec.Code)
	}

	if seen["first"] != "hello-world" {
		t.Errorf("first candidate param: expected %q, got %q", "hello-world", seen["first"])
	}

	if seen["second"] != "hello-world" {
		t.Errorf("second candidate param: expected %q, got %q", "hello-world", seen["second"])
	}

	// The shared request must not retain path values set while matching or
	// handling a candidate.
	if req.PathValue("id") != "" || req.PathValue("slug") != "" {
		t.Errorf("path values leaked onto shared request: id=%q slug=%q", req.PathValue("id"), req.PathValue("slug"))
	}
}

// TestTentativeWriteThenDecline verifies that headers, status and body
// written by a candidate that subsequently declines are fully discarded and
// cannot leak into the response committed by a later candidate.
func TestTentativeWriteThenDecline(t *testing.T) {
	m := New()

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		w.Header().Set("X-Tentative", "first")
		w.WriteHeader(http.StatusTeapot)
		_, _ = w.Write([]byte("partial output that must be discarded"))
		return Decline
	}, "POST")

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		w.Header().Set("X-Tentative", "second")
		w.WriteHeader(http.StatusCreated)
		_, _ = w.Write([]byte("final output"))
		return nil
	}, "POST")

	req := httptest.NewRequest("POST", "/items", strings.NewReader("payload"))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusCreated {
		t.Errorf("expected status 201, got %d", rec.Code)
	}

	if got := rec.Header().Get("X-Tentative"); got != "second" {
		t.Errorf("expected header X-Tentative=second, got %q", got)
	}

	if rec.Body.String() != "final output" {
		t.Errorf("expected body %q, got %q", "final output", rec.Body.String())
	}
}

// TestTentativeAllDeclineFallsThroughNotFound confirms that Decline is not an
// error: when every candidate declines the request the existing NotFound
// handler runs, and it can still read the buffered body.
func TestTentativeAllDeclineFallsThroughNotFound(t *testing.T) {
	m := New()

	notFoundBody := ""
	m.NotFound = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		data, _ := io.ReadAll(r.Body)
		notFoundBody = string(data)
		w.WriteHeader(http.StatusNotFound)
		_, _ = w.Write([]byte("custom not found"))
	})

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		return Decline
	}, "POST")

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		return Decline
	}, "POST")

	req := httptest.NewRequest("POST", "/items", strings.NewReader("leftover"))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusNotFound {
		t.Fatalf("expected status 404, got %d", rec.Code)
	}

	if rec.Body.String() != "custom not found" {
		t.Errorf("expected custom not found body, got %q", rec.Body.String())
	}

	if notFoundBody != "leftover" {
		t.Errorf("NotFound handler could not read buffered body: got %q", notFoundBody)
	}
}

// TestTentativeCancellationPropagation verifies that cancelling the request
// context reaches a candidate that is blocked while reading/processing.
func TestTentativeCancellationPropagation(t *testing.T) {
	m := New()

	sawCancel := make(chan error, 1)

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		// Read part of the replayed body, then block until the request is
		// cancelled.
		buf := make([]byte, 4)
		if _, err := io.ReadFull(r.Body, buf); err != nil {
			return err
		}

		select {
		case <-r.Context().Done():
			sawCancel <- r.Context().Err()
			return r.Context().Err()
		case <-time.After(2 * time.Second):
			return errors.New("cancellation was not propagated")
		}
	}, "POST")

	ctx, cancel := context.WithCancel(context.Background())
	req := httptest.NewRequest("POST", "/items", strings.NewReader("0123456789")).WithContext(ctx)
	rec := httptest.NewRecorder()

	done := make(chan struct{})
	go func() {
		m.ServeHTTP(rec, req)
		close(done)
	}()

	time.Sleep(50 * time.Millisecond)
	cancel()

	select {
	case err := <-sawCancel:
		if !errors.Is(err, context.Canceled) {
			t.Errorf("expected context.Canceled, got %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("candidate never observed cancellation")
	}

	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("ServeHTTP did not return after cancellation")
	}

	if rec.Code != http.StatusInternalServerError {
		t.Errorf("expected status 500 after canceled handler error, got %d", rec.Code)
	}
}

// TestTentativeCancellationDuringBuffering verifies that a request body which
// fails while it is being buffered terminates the request without invoking any
// candidate.
func TestTentativeCancellationDuringBuffering(t *testing.T) {
	m := New()

	invoked := false
	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		invoked = true
		return nil
	}, "POST")

	block := make(chan struct{})
	slowBody := &blockingReader{release: block}

	ctx, cancel := context.WithCancel(context.Background())
	req := httptest.NewRequest("POST", "/items", slowBody).WithContext(ctx)
	rec := httptest.NewRecorder()

	serveDone := make(chan struct{})
	go func() {
		m.ServeHTTP(rec, req)
		close(serveDone)
	}()

	time.Sleep(50 * time.Millisecond)
	cancel()
	close(block)

	select {
	case <-serveDone:
	case <-time.After(2 * time.Second):
		t.Fatal("ServeHTTP did not return")
	}

	if invoked {
		t.Error("candidate must not run when body buffering fails")
	}

	if rec.Code != http.StatusInternalServerError {
		t.Errorf("expected status 500, got %d", rec.Code)
	}
}

type blockingReader struct {
	release chan struct{}
	once    sync.Once
}

func (b *blockingReader) Read(p []byte) (int, error) {
	b.once.Do(func() { <-b.release })
	return 0, errors.New("body read aborted")
}

// TestTentativeContentTypeExample is the documented httptest example: the
// same path is offered to handlers that each accept one Content-Type and
// decline otherwise.
func TestTentativeContentTypeExample(t *testing.T) {
	m := New()

	jsonHandler := func(w http.ResponseWriter, r *http.Request) error {
		if r.Header.Get("Content-Type") != "application/json" {
			return Decline
		}

		body, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}

		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte(`{"received":` + string(body) + `}`))
		return nil
	}

	plainHandler := func(w http.ResponseWriter, r *http.Request) error {
		if r.Header.Get("Content-Type") != "text/plain" {
			return Decline
		}

		body, err := io.ReadAll(r.Body)
		if err != nil {
			return err
		}

		w.Header().Set("Content-Type", "text/plain")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("plain: " + string(body)))
		return nil
	}

	m.HandleTentative("/ingest", jsonHandler, "POST")
	m.HandleTentative("/ingest", plainHandler, "POST")

	var tests = []struct {
		contentType    string
		body           string
		expectedStatus int
		expectedBody   string
	}{
		{"application/json", `{"name":"alice"}`, http.StatusOK, `{"received":{"name":"alice"}}`},
		{"text/plain", "hello", http.StatusOK, "plain: hello"},
		{"application/xml", "<x/>", http.StatusNotFound, "404 page not found\n"},
	}

	for _, test := range tests {
		req := httptest.NewRequest("POST", "/ingest", strings.NewReader(test.body))
		req.Header.Set("Content-Type", test.contentType)

		rec := httptest.NewRecorder()
		m.ServeHTTP(rec, req)

		if rec.Code != test.expectedStatus {
			t.Errorf("Content-Type %q: expected status %d, got %d", test.contentType, test.expectedStatus, rec.Code)
		}

		if rec.Body.String() != test.expectedBody {
			t.Errorf("Content-Type %q: expected body %q, got %q", test.contentType, test.expectedBody, rec.Body.String())
		}
	}
}

// TestTentativeMemoryAndTempFileBudget exercises the in-memory limit, the
// spill to a temporary file, and the hard cap that terminates with a 500.
func TestTentativeMemoryAndTempFileBudget(t *testing.T) {
	before, err := filepath.Glob(filepath.Join(os.TempDir(), "flow-tentative-*"))
	if err != nil {
		t.Fatal(err)
	}

	t.Run("spills to temp file and commits", func(t *testing.T) {
		m := New()
		m.TentativeMemoryLimit = 8
		m.TentativeTempFileLimit = 64

		payload := strings.Repeat("x", 40)

		m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
			_, _ = io.Copy(w, r.Body)
			return nil
		}, "POST")

		req := httptest.NewRequest("POST", "/items", strings.NewReader(payload))
		rec := httptest.NewRecorder()
		m.ServeHTTP(rec, req)

		if rec.Code != http.StatusOK {
			t.Fatalf("expected status 200, got %d", rec.Code)
		}

		if rec.Body.String() != payload {
			t.Errorf("staged body mismatch: got %d bytes, want %d", rec.Body.Len(), len(payload))
		}
	})

	t.Run("exceeding total budget terminates with 500", func(t *testing.T) {
		m := New()
		m.TentativeMemoryLimit = 8
		m.TentativeTempFileLimit = 8 // total budget 16 bytes

		m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
			_, _ = io.Copy(w, r.Body) // 32 bytes, beyond the 16-byte budget
			return nil
		}, "POST")

		req := httptest.NewRequest("POST", "/items", strings.NewReader(strings.Repeat("y", 32)))
		rec := httptest.NewRecorder()
		m.ServeHTTP(rec, req)

		if rec.Code != http.StatusInternalServerError {
			t.Fatalf("expected status 500, got %d", rec.Code)
		}

		// The staged payload (a run of 'y') must never reach the client;
		// only the router's own 500 error body is allowed.
		if strings.Contains(rec.Body.String(), "yyy") {
			t.Errorf("staged output leaked into the error response: %q", rec.Body.String())
		}
	})

	// All temporary files created during the request must be removed.
	after, err := filepath.Glob(filepath.Join(os.TempDir(), "flow-tentative-*"))
	if err != nil {
		t.Fatal(err)
	}

	if len(after) != len(before) {
		t.Errorf("temporary files leaked: %d before, %d after", len(before), len(after))
	}
}

// TestTentativeBodyBudgetExceeded verifies that an over-budget request body
// terminates the request with a 500 before any candidate is tried.
func TestTentativeBodyBudgetExceeded(t *testing.T) {
	m := New()
	m.TentativeMemoryLimit = 8
	m.TentativeTempFileLimit = 8 // total budget 16 bytes

	invoked := 0
	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		invoked++
		return nil
	}, "POST")

	req := httptest.NewRequest("POST", "/items", strings.NewReader(strings.Repeat("z", 64)))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusInternalServerError {
		t.Fatalf("expected status 500, got %d", rec.Code)
	}

	if invoked != 0 {
		t.Errorf("no candidate should run when the body exceeds the budget, ran %d", invoked)
	}
}

// TestTentativeFlushAndHijackRejected confirms that irreversible response
// actions are explicitly refused during a tentative attempt.
func TestTentativeFlushAndHijackRejected(t *testing.T) {
	t.Run("flush is refused", func(t *testing.T) {
		tryFlush := func(w http.ResponseWriter) error {
			if _, ok := w.(http.Flusher); ok {
				t.Error("tentative writer must not implement http.Flusher")
			}
			return http.NewResponseController(w).Flush()
		}

		t.Run("the error is ErrNotSupported", func(t *testing.T) {
			m := New()

			var flushErr error
			m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
				flushErr = tryFlush(w)
				return Decline
			}, "POST")

			req := httptest.NewRequest("POST", "/items", strings.NewReader("x"))
			rec := httptest.NewRecorder()
			m.ServeHTTP(rec, req)

			if !errors.Is(flushErr, http.ErrNotSupported) {
				t.Errorf("expected http.ErrNotSupported from Flush, got %v", flushErr)
			}

			if rec.Code != http.StatusNotFound {
				t.Errorf("expected 404 after clean decline, got %d", rec.Code)
			}
		})

		t.Run("propagating the error terminates with 500", func(t *testing.T) {
			m := New()

			m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
				return tryFlush(w)
			}, "POST")

			req := httptest.NewRequest("POST", "/items", strings.NewReader("x"))
			rec := httptest.NewRecorder()
			m.ServeHTTP(rec, req)

			if rec.Code != http.StatusInternalServerError {
				t.Errorf("expected 500 when the flush error is propagated, got %d", rec.Code)
			}
		})
	})

	t.Run("hijack is refused and cannot take over the connection", func(t *testing.T) {
		t.Run("propagating the error terminates with 500", func(t *testing.T) {
			m := New()

			m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
				hijacker, ok := w.(http.Hijacker)
				if !ok {
					t.Fatal("tentative writer should implement http.Hijacker to refuse explicitly")
				}

				conn, _, err := hijacker.Hijack()
				if err == nil {
					t.Fatal("Hijack must return an error during a tentative attempt")
				}

				if conn != nil {
					t.Fatal("Hijack must not return a real connection")
				}

				return err
			}, "POST")

			req := httptest.NewRequest("POST", "/items", strings.NewReader("x"))
			rec := httptest.NewRecorder()
			m.ServeHTTP(rec, req)

			if rec.Code != http.StatusInternalServerError {
				t.Errorf("expected 500 when the hijack error is propagated, got %d", rec.Code)
			}
		})

		t.Run("declining after a refused hijack safely continues", func(t *testing.T) {
			m := New()

			secondRan := false

			m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
				hijacker, ok := w.(http.Hijacker)
				if !ok {
					t.Fatal("tentative writer should implement http.Hijacker to refuse explicitly")
				}

				if _, _, err := hijacker.Hijack(); err == nil {
					t.Fatal("Hijack must return an error during a tentative attempt")
				}

				// Ignore the refused hijack and decline instead. Because
				// nothing was actually hijacked, the next candidate can run.
				return Decline
			}, "POST")

			m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
				secondRan = true
				w.WriteHeader(http.StatusOK)
				_, _ = w.Write([]byte("second"))
				return nil
			}, "POST")

			req := httptest.NewRequest("POST", "/items", strings.NewReader("x"))
			rec := httptest.NewRecorder()
			m.ServeHTTP(rec, req)

			if !secondRan {
				t.Fatal("the next candidate should run after a refused hijack plus Decline")
			}

			if rec.Code != http.StatusOK || rec.Body.String() != "second" {
				t.Errorf("expected the second candidate's response, got %d %q", rec.Code, rec.Body.String())
			}
		})
	})
}

// TestTentativeRegularRoutePrecedence verifies that regular routes keep their
// first-match-wins behavior and preempt tentative routes entirely.
func TestTentativeRegularRoutePrecedence(t *testing.T) {
	m := New()

	tentativeRan := false
	regularRan := false

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		tentativeRan = true
		return nil
	}, "GET")

	m.HandleFunc("/items", func(w http.ResponseWriter, r *http.Request) {
		regularRan = true
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("regular"))
	}, "GET")

	req := httptest.NewRequest("GET", "/items", nil)
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if !regularRan {
		t.Error("regular handler should have run")
	}

	if tentativeRan {
		t.Error("tentative handler must not run when a regular route matches")
	}

	if rec.Body.String() != "regular" {
		t.Errorf("expected regular response, got %q", rec.Body.String())
	}
}

// TestTentativeMiddlewareIsolation verifies that the middleware chain is
// re-executed for each candidate with request-scoped context that does not
// leak between candidates.
func TestTentativeMiddlewareIsolation(t *testing.T) {
	m := New()

	invocations := 0

	middleware := func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			invocations++
			ctx := context.WithValue(r.Context(), ctxKey("attempt"), invocations)
			next.ServeHTTP(w, r.WithContext(ctx))
		})
	}

	m.Use(middleware)

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		if r.Context().Value(ctxKey("attempt")) != 1 {
			t.Errorf("first candidate attempt marker: expected 1, got %v", r.Context().Value(ctxKey("attempt")))
		}
		return Decline
	}, "GET")

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		if r.Context().Value(ctxKey("attempt")) != 2 {
			t.Errorf("second candidate attempt marker: expected 2, got %v", r.Context().Value(ctxKey("attempt")))
		}
		w.WriteHeader(http.StatusOK)
		return nil
	}, "GET")

	req := httptest.NewRequest("GET", "/items", nil)
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected status 200, got %d", rec.Code)
	}

	if invocations != 2 {
		t.Errorf("expected middleware to run twice, ran %d times", invocations)
	}
}

// TestTentativeHandlerError verifies that a non-Decline error terminates
// processing with a 500 and does not reach later candidates.
func TestTentativeHandlerError(t *testing.T) {
	m := New()

	laterRan := false
	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		return errors.New("boom")
	}, "POST")

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		laterRan = true
		return nil
	}, "POST")

	req := httptest.NewRequest("POST", "/items", strings.NewReader("x"))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusInternalServerError {
		t.Errorf("expected status 500, got %d", rec.Code)
	}

	if laterRan {
		t.Error("later candidate must not run after a genuine handler error")
	}
}

// TestTentativeMethodNotAllowed verifies method negotiation still works when
// only tentative routes match the path.
func TestTentativeMethodNotAllowed(t *testing.T) {
	m := New()

	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		return nil
	}, "POST")

	req := httptest.NewRequest("GET", "/items", nil)
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("expected status 405, got %d", rec.Code)
	}

	if got := rec.Header().Get("Allow"); !strings.Contains(got, http.MethodPost) {
		t.Errorf("expected Allow header to contain POST, got %q", got)
	}
}

// TestTentativeDeclineWinsOverMethodNotAllowed confirms the "all candidates
// refused" rule: when same-method tentative candidates all decline, the
// request goes to NotFound even though the path also has a route registered
// for a different method (which would otherwise produce a 405).
func TestTentativeDeclineWinsOverMethodNotAllowed(t *testing.T) {
	m := New()

	// A same-method candidate that always declines.
	m.HandleTentative("/items", func(w http.ResponseWriter, r *http.Request) error {
		return Decline
	}, "POST")

	// A route for a different method on the same path.
	m.HandleFunc("/items", func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
	}, "GET")

	req := httptest.NewRequest("POST", "/items", strings.NewReader("data"))
	rec := httptest.NewRecorder()
	m.ServeHTTP(rec, req)

	if rec.Code != http.StatusNotFound {
		t.Fatalf("expected 404 after all same-method candidates declined, got %d", rec.Code)
	}
}

// TestTentativeConcurrentRequests exercises the per-request buffering and
// per-candidate error holders under the race detector.
func TestTentativeConcurrentRequests(t *testing.T) {
	m := New()

	m.HandleTentative("/items/:id", func(w http.ResponseWriter, r *http.Request) error {
		if r.PathValue("id") == "decline" {
			return Decline
		}
		body, _ := io.ReadAll(r.Body)
		_, _ = w.Write(body)
		return nil
	}, "POST")

	var wg sync.WaitGroup
	for i := 0; i < 20; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			id := "accept"
			if i%2 == 0 {
				id = "decline"
			}

			req := httptest.NewRequest("POST", "/items/"+id, strings.NewReader("body-"+id))
			rec := httptest.NewRecorder()
			m.ServeHTTP(rec, req)

			if id == "accept" && rec.Body.String() != "body-accept" {
				t.Errorf("expected replayed body, got %q", rec.Body.String())
			}

			if id == "decline" && rec.Code != http.StatusNotFound {
				t.Errorf("expected 404 for declining candidate, got %d", rec.Code)
			}
		}(i)
	}
	wg.Wait()
}

type ctxKey string
