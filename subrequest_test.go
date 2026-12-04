package chi

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// newSubRequestRouter builds a small router with a page handler composing
// internal fragment endpoints. It is reused across the tests below.
func newSubRequestRouter() *Mux {
	r := NewRouter()

	// Middleware on the fragment route must run for subrequests too.
	r.Route("/fragments", func(r Router) {
		r.Use(func(next http.Handler) http.Handler {
			return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				w.Header().Set("X-Fragment-Middleware", "ran")
				next.ServeHTTP(w, r)
			})
		})

		r.Get("/users/{id}", func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("X-User", URLParam(r, "id"))
			w.WriteHeader(http.StatusOK)
			fmt.Fprintf(w, "user:%s", URLParam(r, "id"))
		})

		r.Get("/posts/{id}", func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Content-Type", "text/plain")
			fmt.Fprintf(w, "post:%s", URLParam(r, "id"))
		})

		r.Get("/flaky", func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusBadGateway)
			_, _ = w.Write([]byte("fragment unavailable"))
		})

		r.Get("/slow", func(w http.ResponseWriter, r *http.Request) {
			<-r.Context().Done()
			w.WriteHeader(http.StatusGatewayTimeout)
		})

		r.Get("/stream", func(w http.ResponseWriter, r *http.Request) {
			flusher, _ := w.(http.Flusher)
			for i := 0; i < 3; i++ {
				fmt.Fprintf(w, "chunk%d", i)
				if flusher != nil {
					flusher.Flush()
				}
			}
		})

		r.Get("/trailers", func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Trailer", "X-At-End")
			w.Header().Set(http.TrailerPrefix+"X-At-End", "done")
			_, _ = w.Write([]byte("with-trailer"))
		})

		r.Get("/hijack", func(w http.ResponseWriter, r *http.Request) {
			conn, _, err := http.NewResponseController(w).Hijack()
			if conn != nil {
				_ = conn.Close()
			}
			fmt.Fprintf(w, "hijack err: %v", err)
		})

		r.Get("/push", func(w http.ResponseWriter, r *http.Request) {
			pusher, ok := w.(http.Pusher)
			if !ok {
				_, _ = w.Write([]byte("pusher unavailable"))
				return
			}
			err := pusher.Push("/fragments/users/1", nil)
			fmt.Fprintf(w, "push err: %v", err)
		})

		r.Get("/boom", func(w http.ResponseWriter, r *http.Request) {
			panic("fragment explosion")
		})

		// A fragment that itself fans out into nested subrequests.
		r.Get("/nested", func(w http.ResponseWriter, r *http.Request) {
			resp, err := SubRequest(r, http.MethodGet, "/fragments/users/nested", SubRequestOptions{})
			if err != nil {
				var sre *SubRequestError
				if errors.As(err, &sre) {
					w.WriteHeader(http.StatusInternalServerError)
					fmt.Fprintf(w, "nested failed: %s", sre.Kind)
					return
				}
				w.WriteHeader(http.StatusInternalServerError)
				fmt.Fprintf(w, "nested failed: %v", err)
				return
			}
			_, _ = w.Write(resp.Body())
		})
	})

	// The page handler composes two fragments in parallel and degrades
	// gracefully when one of them fails.
	r.Get("/page", func(w http.ResponseWriter, r *http.Request) {
		type fragmentResult struct {
			name string
			body []byte
			err  error
		}
		results := make(chan fragmentResult, 2)
		var wg sync.WaitGroup
		wg.Add(2)

		go func() {
			defer wg.Done()
			resp, err := SubRequest(r, http.MethodGet, "/fragments/users/42", SubRequestOptions{})
			if err != nil {
				results <- fragmentResult{name: "users", err: err}
				return
			}
			results <- fragmentResult{name: "users", body: resp.Body()}
		}()

		go func() {
			defer wg.Done()
			resp, err := SubRequest(r, http.MethodGet, "/fragments/posts/7", SubRequestOptions{})
			if err != nil {
				results <- fragmentResult{name: "posts", err: err}
				return
			}
			results <- fragmentResult{name: "posts", body: resp.Body()}
		}()

		wg.Wait()
		close(results)

		w.Header().Set("Content-Type", "text/html")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("<page>"))
		for res := range results {
			if res.err != nil {
				// Demonstrate how the main page handles a failing fragment.
				_, _ = fmt.Fprintf(w, "<%s error=%q />", res.name, res.err.Error())
				continue
			}
			_, _ = fmt.Fprintf(w, "<%s>%s</%s>", res.name, res.body, res.name)
		}
		_, _ = w.Write([]byte("</page>"))
	})

	// A page that includes an intentionally failing fragment, to exercise
	// the degradation path without panicking.
	r.Get("/page-with-failure", func(w http.ResponseWriter, r *http.Request) {
		resp, err := SubRequest(r, http.MethodGet, "/fragments/flaky", SubRequestOptions{})
		w.WriteHeader(http.StatusOK)
		if err != nil {
			_, _ = fmt.Fprintf(w, "error: %v", err)
			return
		}
		_, _ = fmt.Fprintf(w, "fragment status=%d body=%s", resp.Status(), resp.Body())
	})

	return r
}

// serveInProcess routes req through r entirely in-process using
// httptest.NewRecorder: no listener and no real socket are involved.
func serveInProcess(r *Mux, req *http.Request) *httptest.ResponseRecorder {
	rec := httptest.NewRecorder()
	r.ServeHTTP(rec, req)
	return rec
}

func TestSubRequestParallelFragments(t *testing.T) {
	r := newSubRequestRouter()

	req := httptest.NewRequest(http.MethodGet, "/page", nil)
	rec := serveInProcess(r, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected status 200, got %d", rec.Code)
	}
	body := rec.Body.String()
	if !strings.Contains(body, "<users>user:42</users>") {
		t.Errorf("page body missing users fragment: %q", body)
	}
	if !strings.Contains(body, "<posts>post:7</posts>") {
		t.Errorf("page body missing posts fragment: %q", body)
	}
	if !strings.HasPrefix(body, "<page>") || !strings.HasSuffix(body, "</page>") {
		t.Errorf("page body has wrong envelope: %q", body)
	}
}

func TestSubRequestRunsRouteMiddleware(t *testing.T) {
	r := newSubRequestRouter()

	var resp *SubResponse
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var err error
		resp, err = SubRequest(r, http.MethodGet, "/fragments/users/9", SubRequestOptions{})
		if err != nil {
			t.Fatalf("unexpected subrequest error: %v", err)
		}
	})
	r.Get("/mw-check", handler)

	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/mw-check", nil))

	if got := resp.Header().Get("X-Fragment-Middleware"); got != "ran" {
		t.Errorf("fragment middleware did not run; header = %q", got)
	}
	if got := resp.Header().Get("X-User"); got != "9" {
		t.Errorf("expected X-User=9, got %q", got)
	}
	if got := string(resp.Body()); got != "user:9" {
		t.Errorf("unexpected body %q", got)
	}
}

func TestSubRequestIndependentRoutingState(t *testing.T) {
	r := newSubRequestRouter()

	var (
		parentPattern  string
		parentParams   RouteParams
		subPattern     string
		subParams      RouteParams
		parentAfter    string
		parentParamKey string
	)
	r.Get("/outer/{outerID}", func(w http.ResponseWriter, r *http.Request) {
		parentRctx := RouteContext(r.Context())
		parentPattern = parentRctx.RoutePattern()
		parentParams = RouteParams{
			Keys:   append([]string(nil), parentRctx.URLParams.Keys...),
			Values: append([]string(nil), parentRctx.URLParams.Values...),
		}
		parentParamKey = r.Pattern

		resp, err := SubRequest(r, http.MethodGet, "/fragments/users/77", SubRequestOptions{})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
		subPattern = resp.RoutePattern()
		subParams = resp.URLParams()

		// Reading the parent's routing context after the subrequest must
		// show the parent's own state untouched.
		after := RouteContext(r.Context())
		parentAfter = after.RoutePattern()
		parentParamKey = r.Pattern
		if got := after.URLParam("outerID"); got != "abc" {
			t.Errorf("parent outerID param changed to %q", got)
		}
		if got := after.URLParam("id"); got != "" {
			t.Errorf("subrequest param id=%q leaked into parent context", got)
		}
	})

	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/outer/abc", nil))

	if parentPattern != "/outer/{outerID}" {
		t.Errorf("unexpected parent pattern %q", parentPattern)
	}
	if parentAfter != parentPattern {
		t.Errorf("parent route pattern mutated by subrequest: before=%q after=%q", parentPattern, parentAfter)
	}
	if parentParamKey != "/outer/{outerID}" {
		t.Errorf("parent r.Pattern mutated to %q", parentParamKey)
	}
	if len(parentParams.Keys) != 1 || parentParams.Keys[0] != "outerID" || parentParams.Values[0] != "abc" {
		t.Errorf("unexpected parent params: %+v", parentParams)
	}
	if subPattern != "/fragments/users/{id}" {
		t.Errorf("unexpected subrequest pattern %q", subPattern)
	}
	// The mounted /fragments subrouter also contributes its mount wildcard
	// "*" param, so assert on the param that matters rather than the slice.
	paramValue := func(params RouteParams, key string) string {
		for i, k := range params.Keys {
			if k == key {
				return params.Values[i]
			}
		}
		return ""
	}
	if got := paramValue(subParams, "id"); got != "77" {
		t.Errorf("subrequest id param = %q, want 77 (params: %+v)", got, subParams)
	}
	if got := paramValue(subParams, "outerID"); got != "" {
		t.Errorf("parent outerID param leaked into subrequest: %q", got)
	}
}

func TestSubRequestHeadersOptIn(t *testing.T) {
	r := NewRouter()

	var seen http.Header
	r.Get("/internal", func(w http.ResponseWriter, r *http.Request) {
		seen = r.Header.Clone()
		w.WriteHeader(http.StatusNoContent)
	})
	r.Get("/entry", func(w http.ResponseWriter, r *http.Request) {
		_, err := SubRequest(r, http.MethodGet, "/internal", SubRequestOptions{
			ForwardHeaders: []string{"X-Trace-Id"},
			Header: http.Header{
				"X-Internal": []string{"yes"},
			},
		})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
	})

	req := httptest.NewRequest(http.MethodGet, "/entry", nil)
	// Sensitive headers present on the inbound request must not leak.
	req.Header.Set("Authorization", "Bearer secret")
	req.Header.Set("Cookie", "session=topsecret")
	req.Header.Set("X-Trace-Id", "trace-123")
	serveInProcess(r, req)

	if got := seen.Get("Authorization"); got != "" {
		t.Errorf("Authorization leaked into subrequest: %q", got)
	}
	if got := seen.Get("Cookie"); got != "" {
		t.Errorf("Cookie leaked into subrequest: %q", got)
	}
	if got := seen.Get("X-Trace-Id"); got != "trace-123" {
		t.Errorf("explicitly forwarded header missing: %q", got)
	}
	if got := seen.Get("X-Internal"); got != "yes" {
		t.Errorf("explicitly set header missing: %q", got)
	}
}

func TestSubRequestIsolatedResponseState(t *testing.T) {
	r := newSubRequestRouter()

	var resp *SubResponse
	r.Get("/capture", func(w http.ResponseWriter, r *http.Request) {
		var err error
		resp, err = SubRequest(r, http.MethodGet, "/fragments/posts/3", SubRequestOptions{})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
		// The parent writer must not have inherited the fragment headers.
		if w.Header().Get("Content-Type") != "" {
			t.Errorf("fragment header leaked into parent response")
		}
		w.WriteHeader(http.StatusAccepted)
	})

	rec := serveInProcess(r, httptest.NewRequest(http.MethodGet, "/capture", nil))

	if rec.Code != http.StatusAccepted {
		t.Errorf("parent status changed by subrequest: got %d", rec.Code)
	}
	if resp.Status() != http.StatusOK {
		t.Errorf("expected sub status 200, got %d", resp.Status())
	}
	if got := resp.Header().Get("Content-Type"); !strings.HasPrefix(got, "text/plain") {
		t.Errorf("unexpected sub content type %q", got)
	}
	if string(resp.Body()) != "post:3" {
		t.Errorf("unexpected sub body %q", resp.Body())
	}
}

func TestSubRequestFlushCollectsChunks(t *testing.T) {
	r := newSubRequestRouter()

	var resp *SubResponse
	r.Get("/streaming", func(w http.ResponseWriter, r *http.Request) {
		var err error
		resp, err = SubRequest(r, http.MethodGet, "/fragments/stream", SubRequestOptions{})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/streaming", nil))

	if resp.FlushCount() != 3 {
		t.Errorf("expected 3 flushes, got %d", resp.FlushCount())
	}
	chunks := resp.FlushedChunks()
	if len(chunks) != 3 {
		t.Fatalf("expected 3 captured chunks, got %d", len(chunks))
	}
	for i, chunk := range chunks {
		want := fmt.Sprintf("chunk%d", i)
		if string(chunk) != want {
			t.Errorf("chunk %d = %q, want %q", i, chunk, want)
		}
	}
	if got := string(resp.Body()); got != "chunk0chunk1chunk2" {
		t.Errorf("reassembled body mismatch: %q", got)
	}
	if resp.Status() != http.StatusOK {
		t.Errorf("flush should commit status 200, got %d", resp.Status())
	}
}

func TestSubRequestTrailers(t *testing.T) {
	r := newSubRequestRouter()

	var resp *SubResponse
	r.Get("/trailer-check", func(w http.ResponseWriter, r *http.Request) {
		var err error
		resp, err = SubRequest(r, http.MethodGet, "/fragments/trailers", SubRequestOptions{})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/trailer-check", nil))

	if got := resp.Trailer().Get("X-At-End"); got != "done" {
		t.Errorf("trailer not captured: %q", got)
	}
	if got := resp.Header().Get(http.TrailerPrefix + "X-At-End"); got != "" {
		t.Errorf("trailer-prefixed header was not moved out of header map: %q", got)
	}
	if got := string(resp.Body()); got != "with-trailer" {
		t.Errorf("unexpected body %q", got)
	}
}

func TestSubRequestHijackAndPushRejected(t *testing.T) {
	r := newSubRequestRouter()

	var hijackBody, pushBody string
	r.Get("/reject", func(w http.ResponseWriter, r *http.Request) {
		hijackResp, err := SubRequest(r, http.MethodGet, "/fragments/hijack", SubRequestOptions{})
		if err != nil {
			t.Fatalf("hijack subrequest returned error: %v", err)
		}
		hijackBody = string(hijackResp.Body())

		pushResp, err := SubRequest(r, http.MethodGet, "/fragments/push", SubRequestOptions{})
		if err != nil {
			t.Fatalf("push subrequest returned error: %v", err)
		}
		pushBody = string(pushResp.Body())
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/reject", nil))

	if !strings.Contains(hijackBody, ErrSubRequestUnsupported.Error()) {
		t.Errorf("hijack not explicitly rejected, body=%q", hijackBody)
	}
	if !strings.Contains(pushBody, ErrSubRequestUnsupported.Error()) {
		t.Errorf("push not explicitly rejected, body=%q", pushBody)
	}
}

func TestSubRequestPanicIsRecoveredAsIdentifiableError(t *testing.T) {
	r := newSubRequestRouter()

	var subErr error
	r.Get("/panic-check", func(w http.ResponseWriter, r *http.Request) {
		_, subErr = SubRequest(r, http.MethodGet, "/fragments/boom", SubRequestOptions{})
	})
	rec := serveInProcess(r, httptest.NewRequest(http.MethodGet, "/panic-check", nil))

	// The parent request must keep running: a panicking fragment is contained.
	if rec.Code != http.StatusOK {
		t.Fatalf("parent request should survive fragment panic, got status %d", rec.Code)
	}
	if subErr == nil {
		t.Fatal("expected an error from panicking subrequest, got nil")
	}
	var sre *SubRequestError
	if !errors.As(subErr, &sre) {
		t.Fatalf("expected *SubRequestError, got %T: %v", subErr, subErr)
	}
	if sre.Kind != SubRequestPanic {
		t.Errorf("expected kind %q, got %q", SubRequestPanic, sre.Kind)
	}
	if !errors.Is(subErr, ErrSubRequestPanic) {
		t.Error("errors.Is(err, ErrSubRequestPanic) is false")
	}
	if fmt.Sprint(sre.Panic) != "fragment explosion" {
		t.Errorf("recovered panic value mismatch: %v", sre.Panic)
	}
}

func TestSubRequestParentCancellationPropagates(t *testing.T) {
	r := newSubRequestRouter()

	ctx, cancel := context.WithCancel(context.Background())
	req := httptest.NewRequest(http.MethodGet, "/x", nil).WithContext(ctx)

	var subErr error
	done := make(chan struct{})
	r.Get("/x", func(w http.ResponseWriter, r *http.Request) {
		go func() {
			_, subErr = SubRequest(r, http.MethodGet, "/fragments/slow", SubRequestOptions{})
			close(done)
		}()
		cancel()
		<-done
	})

	serveInProcess(r, req)

	if subErr == nil {
		t.Fatal("expected subrequest to fail after parent cancellation")
	}
	var sre *SubRequestError
	if !errors.As(subErr, &sre) || sre.Kind != SubRequestCanceled {
		t.Fatalf("expected canceled SubRequestError, got %T: %v", subErr, subErr)
	}
	if !errors.Is(subErr, ErrSubRequestCanceled) {
		t.Error("errors.Is(err, ErrSubRequestCanceled) is false")
	}
	if !errors.Is(subErr, context.Canceled) {
		t.Error("underlying context.Canceled should be reachable via errors.Is")
	}
}

func TestSubRequestDeadlinePropagates(t *testing.T) {
	r := newSubRequestRouter()

	var subErr error
	r.Get("/deadline", func(w http.ResponseWriter, r *http.Request) {
		_, subErr = SubRequest(r, http.MethodGet, "/fragments/slow", SubRequestOptions{})
	})

	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Millisecond)
	defer cancel()
	req := httptest.NewRequest(http.MethodGet, "/deadline", nil).WithContext(ctx)
	serveInProcess(r, req)

	var sre *SubRequestError
	if !errors.As(subErr, &sre) || sre.Kind != SubRequestCanceled {
		t.Fatalf("expected canceled SubRequestError, got %T: %v", subErr, subErr)
	}
	if !errors.Is(subErr, context.DeadlineExceeded) {
		t.Error("underlying context.DeadlineExceeded should be reachable via errors.Is")
	}
}

func TestSubRequestBudgetSharedAcrossTree(t *testing.T) {
	r := NewRouter()

	// Failures may surface at any level of the parallel tree depending on
	// scheduling, so collect them centrally rather than at one fixed depth.
	var (
		leafCalls    atomic.Int32
		branchCalls  atomic.Int32
		treeErrors   []error
		treeErrorsMu sync.Mutex
	)
	recordError := func(err error) {
		treeErrorsMu.Lock()
		treeErrors = append(treeErrors, err)
		treeErrorsMu.Unlock()
	}

	r.Get("/leaf", func(w http.ResponseWriter, r *http.Request) {
		leafCalls.Add(1)
		w.WriteHeader(http.StatusOK)
	})

	// Each /branch request fires three leaf subrequests in parallel.
	r.Get("/branch", func(w http.ResponseWriter, r *http.Request) {
		branchCalls.Add(1)
		var wg sync.WaitGroup
		for i := 0; i < 3; i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				if _, err := SubRequest(r, http.MethodGet, "/leaf", SubRequestOptions{}); err != nil {
					recordError(err)
				}
			}()
		}
		wg.Wait()
		w.WriteHeader(http.StatusOK)
	})

	r.Get("/root", func(w http.ResponseWriter, r *http.Request) {
		// Two parallel branches share one cumulative budget of 4 subrequests.
		ctx := WithSubRequestBudget(r.Context(), 4, DefaultSubRequestDepth)
		r = r.WithContext(ctx)

		var wg sync.WaitGroup
		for i := 0; i < 2; i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				if _, err := SubRequest(r, http.MethodGet, "/branch", SubRequestOptions{}); err != nil {
					recordError(err)
				}
			}()
		}
		wg.Wait()
	})

	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/root", nil))

	if len(treeErrors) == 0 {
		t.Fatal("shared cumulative budget was not enforced: no subrequest was rejected")
	}
	for _, err := range treeErrors {
		if !errors.Is(err, ErrSubRequestBudget) {
			t.Errorf("expected only budget errors, got: %v", err)
		}
	}
	// Every subrequest handler that actually ran consumed one reservation,
	// so the number of branch and leaf handlers combined cannot exceed 4.
	ran := branchCalls.Load() + leafCalls.Load()
	if ran > 4 {
		t.Errorf("%d subrequest handlers ran despite budget of 4", ran)
	}
}

func TestSubRequestNestedDepthExceeded(t *testing.T) {
	r := NewRouter()

	// /d recurses into itself until the depth budget stops the chain.
	r.Get("/d", func(w http.ResponseWriter, r *http.Request) {
		resp, err := SubRequest(r, http.MethodGet, "/d", SubRequestOptions{})
		if err != nil {
			var sre *SubRequestError
			if errors.As(err, &sre) && sre.Kind == SubRequestDepthExceeded {
				w.WriteHeader(http.StatusOK)
				_, _ = fmt.Fprintf(w, "stopped at depth %d", sre.Depth)
				return
			}
			w.WriteHeader(http.StatusInternalServerError)
			_, _ = fmt.Fprintf(w, "unexpected: %v", err)
			return
		}
		_, _ = w.Write(resp.Body())
	})

	ctx := WithSubRequestBudget(context.Background(), 100, 3)
	req := httptest.NewRequest(http.MethodGet, "/d", nil).WithContext(ctx)
	rec := serveInProcess(r, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d body=%q", rec.Code, rec.Body.String())
	}
	if got := rec.Body.String(); got != "stopped at depth 4" {
		t.Errorf("depth limit not reported as expected: %q", got)
	}
}

func TestSubRequestBudgetCountExceeded(t *testing.T) {
	r := NewRouter()
	r.Get("/leaf", func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte("ok"))
	})

	var lastErr error
	r.Get("/fan", func(w http.ResponseWriter, r *http.Request) {
		for i := 0; i < 5; i++ {
			if _, err := SubRequest(r, http.MethodGet, "/leaf", SubRequestOptions{}); err != nil {
				lastErr = err
				break
			}
		}
	})

	ctx := WithSubRequestBudget(context.Background(), 2, DefaultSubRequestDepth)
	req := httptest.NewRequest(http.MethodGet, "/fan", nil).WithContext(ctx)
	serveInProcess(r, req)

	var sre *SubRequestError
	if !errors.As(lastErr, &sre) || sre.Kind != SubRequestBudgetExceeded {
		t.Fatalf("expected budget-exceeded error, got %T: %v", lastErr, lastErr)
	}
	if sre.Requests != 3 || sre.MaxRequests != 2 {
		t.Errorf("error budget counters wrong: requests=%d max=%d", sre.Requests, sre.MaxRequests)
	}
	if !errors.Is(lastErr, ErrSubRequestBudget) {
		t.Error("errors.Is(err, ErrSubRequestBudget) is false")
	}
}

func TestSubRequestPageHandlesFragmentFailure(t *testing.T) {
	r := newSubRequestRouter()

	rec := serveInProcess(r, httptest.NewRequest(http.MethodGet, "/page-with-failure", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("page itself should answer 200 even when a fragment fails, got %d", rec.Code)
	}
	body := rec.Body.String()
	if !strings.Contains(body, "fragment status=502") {
		t.Errorf("page did not surface the fragment status: %q", body)
	}
	if !strings.Contains(body, "fragment unavailable") {
		t.Errorf("page did not surface the fragment body: %q", body)
	}
}

func TestSubRequestInvalidInputs(t *testing.T) {
	r := NewRouter()
	r.Get("/leaf", func(w http.ResponseWriter, r *http.Request) {})
	r.Get("/entry", func(w http.ResponseWriter, r *http.Request) {
		cases := []struct {
			name   string
			method string
			target string
		}{
			{"bad method", "BOGUS", "/leaf"},
			{"relative target", http.MethodGet, "leaf"},
			{"empty method", "", "/leaf"},
		}
		for _, tc := range cases {
			if _, err := SubRequest(r, tc.method, tc.target, SubRequestOptions{}); err == nil {
				t.Errorf("%s: expected error", tc.name)
			} else if !errors.Is(err, ErrSubRequestInvalid) {
				t.Errorf("%s: expected ErrSubRequestInvalid, got %v", tc.name, err)
			}
		}
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/entry", nil))
}

func TestSubRequestBudgetConsumedEvenOnPanic(t *testing.T) {
	r := newSubRequestRouter()

	var errs []error
	r.Get("/twice", func(w http.ResponseWriter, r *http.Request) {
		_, err1 := SubRequest(r, http.MethodGet, "/fragments/boom", SubRequestOptions{})
		_, err2 := SubRequest(r, http.MethodGet, "/fragments/boom", SubRequestOptions{})
		errs = []error{err1, err2}
	})

	ctx := WithSubRequestBudget(context.Background(), 2, DefaultSubRequestDepth)
	req := httptest.NewRequest(http.MethodGet, "/twice", nil).WithContext(ctx)
	serveInProcess(r, req)

	for i, err := range errs {
		var sre *SubRequestError
		if !errors.As(err, &sre) || sre.Kind != SubRequestPanic {
			t.Errorf("call %d: expected panic error, got %v", i, err)
		}
		if sre.Requests != i+1 {
			t.Errorf("call %d: budget counter = %d, want %d", i, sre.Requests, i+1)
		}
	}

	// The third call must fail on the exhausted budget rather than panic.
	_, err := r.SubRequest(
		httptest.NewRequest(http.MethodGet, "/twice", nil).WithContext(ctx),
		http.MethodGet, "/fragments/boom", SubRequestOptions{},
	)
	if !errors.Is(err, ErrSubRequestBudget) {
		t.Fatalf("expected budget exhaustion after panic calls, got: %v", err)
	}
}

func TestSubRequestBodyForwarded(t *testing.T) {
	r := NewRouter()
	r.Post("/echo", func(w http.ResponseWriter, r *http.Request) {
		data, _ := io.ReadAll(r.Body)
		_, _ = w.Write(data)
	})
	r.Get("/entry", func(w http.ResponseWriter, r *http.Request) {
		resp, err := SubRequest(r, http.MethodPost, "/echo", SubRequestOptions{
			Body: strings.NewReader("payload"),
		})
		if err != nil {
			t.Fatalf("subrequest failed: %v", err)
		}
		if got := string(resp.Body()); got != "payload" {
			t.Errorf("body not forwarded, got %q", got)
		}
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/entry", nil))
}

func TestSubRequestDefaultBudgetSharedDownTree(t *testing.T) {
	r := NewRouter()

	// Recurse with no explicit budget installed; the lazily-created default
	// budget must still be shared so the default depth limit eventually stops
	// the chain rather than every level getting a fresh budget.
	r.Get("/recurse", func(w http.ResponseWriter, r *http.Request) {
		resp, err := SubRequest(r, http.MethodGet, "/recurse", SubRequestOptions{})
		if err == nil {
			// Propagate the deepest response up to the external caller.
			_, _ = w.Write(resp.Body())
			return
		}
		var sre *SubRequestError
		if errors.As(err, &sre) && sre.Kind == SubRequestDepthExceeded {
			w.WriteHeader(http.StatusOK)
			_, _ = fmt.Fprintf(w, "stopped at depth %d", sre.Depth)
			return
		}
		t.Errorf("unexpected error: %v", err)
	})

	rec := serveInProcess(r, httptest.NewRequest(http.MethodGet, "/recurse", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d body=%q", rec.Code, rec.Body.String())
	}
	if got := rec.Body.String(); got != "stopped at depth 9" {
		t.Errorf("default depth budget not shared down the tree: %q", got)
	}
}

func TestSubRequestNotFoundAndMethodNotAllowed(t *testing.T) {
	r := NewRouter()
	r.Get("/only-get", func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte("get"))
	})

	var (
		notFoundResp *SubResponse
		mnaResp      *SubResponse
	)
	r.Get("/entry", func(w http.ResponseWriter, r *http.Request) {
		var err error
		notFoundResp, err = SubRequest(r, http.MethodGet, "/missing", SubRequestOptions{})
		if err != nil {
			t.Fatalf("not-found subrequest errored: %v", err)
		}
		mnaResp, err = SubRequest(r, http.MethodPost, "/only-get", SubRequestOptions{})
		if err != nil {
			t.Fatalf("method-not-allowed subrequest errored: %v", err)
		}
	})
	serveInProcess(r, httptest.NewRequest(http.MethodGet, "/entry", nil))

	if notFoundResp.Status() != http.StatusNotFound {
		t.Errorf("expected 404, got %d", notFoundResp.Status())
	}
	if mnaResp.Status() != http.StatusMethodNotAllowed {
		t.Errorf("expected 405, got %d", mnaResp.Status())
	}
	if got := mnaResp.Header().Get("Allow"); !strings.Contains(got, http.MethodGet) {
		t.Errorf("expected Allow header with GET, got %q", got)
	}
}
