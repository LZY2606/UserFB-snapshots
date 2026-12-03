package chi

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// serve runs the router in-process. No listener is opened.
func serveSubrequest(t *testing.T, r http.Handler, req *http.Request) *httptest.ResponseRecorder {
	t.Helper()
	rec := httptest.NewRecorder()
	r.ServeHTTP(rec, req)
	return rec
}

func TestSubrequestIndependentResponse(t *testing.T) {
	r := NewRouter()
	r.Use(func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
			w.Header().Set("X-App-Middleware", "ran")
			next.ServeHTTP(w, req)
		})
	})

	// Inline middleware for this route only, proving the target route's own
	// middleware stack runs for subrequests.
	r.With(func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
			w.Header().Set("X-Route-Middleware", "ran")
			next.ServeHTTP(w, req)
		})
	}).Get("/frag/{slug}", func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("X-Slug", URLParam(req, "slug"))
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte("fragment:" + URLParam(req, "slug") + ":" + URLParam(req, "id")))
	})

	var parentCtxBefore *Context
	r.Get("/page/{id}", func(w http.ResponseWriter, req *http.Request) {
		parentCtxBefore = RouteContext(req.Context())
		beforeParams := fmt.Sprintf("%v", parentCtxBefore.URLParams)
		beforePattern := parentCtxBefore.RoutePattern()

		resp, err := Subrequest(req, "GET", "/frag/abc", &SubrequestOptions{
			Header: http.Header{"X-Custom": []string{"explicit"}},
		})
		if err != nil {
			t.Fatalf("subrequest: %v", err)
		}
		if resp.StatusCode != http.StatusCreated {
			t.Fatalf("status = %d, want 201", resp.StatusCode)
		}
		if got := resp.URLParam("slug"); got != "abc" {
			t.Fatalf("child URLParam(slug) = %q, want %q", got, "abc")
		}
		if got := resp.URLParam("id"); got != "" {
			t.Fatalf("child inherited parent URLParam(id) = %q, want empty", got)
		}
		if got := resp.RoutePattern; got != "/frag/{slug}" {
			t.Fatalf("child RoutePattern = %q, want %q", got, "/frag/{slug}")
		}
		if got := resp.Header.Get("X-App-Middleware"); got != "ran" {
			t.Fatalf("root middleware did not run, X-App-Middleware = %q", got)
		}
		if got := resp.Header.Get("X-Route-Middleware"); got != "ran" {
			t.Fatalf("route middleware did not run, X-Route-Middleware = %q", got)
		}
		if got := resp.Header.Get("X-Slug"); got != "abc" {
			t.Fatalf("X-Slug = %q, want %q", got, "abc")
		}
		if got := resp.String(); got != "fragment:abc:" {
			t.Fatalf("body = %q", got)
		}

		// Parent routing state must remain untouched after the subrequest.
		if got, want := fmt.Sprintf("%v", parentCtxBefore.URLParams), beforeParams; got != want {
			t.Fatalf("parent URLParams mutated: got %s, want %s", got, want)
		}
		if got := parentCtxBefore.RoutePattern(); got != beforePattern {
			t.Fatalf("parent RoutePattern mutated: got %q, want %q", got, beforePattern)
		}
		if got := URLParam(req, "id"); got != "42" {
			t.Fatalf("parent URLParam(id) = %q, want %q", got, "42")
		}
		w.Write([]byte("page:" + URLParam(req, "id")))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page/42", nil))
	if got := rec.Body.String(); got != "page:42" {
		t.Fatalf("parent body = %q", got)
	}
	if parentCtxBefore == nil {
		t.Fatal("parent handler did not run")
	}
}

func TestSubrequestHeaderCopyIsExplicit(t *testing.T) {
	r := NewRouter()
	r.Get("/echo", func(w http.ResponseWriter, req *http.Request) {
		for _, name := range []string{"Authorization", "Cookie", "X-Request-Id", "X-Trace"} {
			fmt.Fprintf(w, "%s=%s\n", name, req.Header.Get(name))
		}
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/echo", &SubrequestOptions{
			CopyHeaders: []string{"x-request-id"},
		})
		if err != nil {
			t.Fatalf("subrequest: %v", err)
		}
		w.Write(resp.Body)
	})

	req := httptest.NewRequest("GET", "/page", nil)
	req.Header.Set("Authorization", "Bearer secret")
	req.Header.Set("Cookie", "session=secret")
	req.Header.Set("X-Request-Id", "req-1")
	req.Header.Set("X-Trace", "trace-1")

	rec := serveSubrequest(t, r, req)
	want := "Authorization=\nCookie=\nX-Request-Id=req-1\nX-Trace=\n"
	if got := rec.Body.String(); got != want {
		t.Fatalf("echoed headers = %q, want %q", got, want)
	}
}

func TestSubrequestParallel(t *testing.T) {
	var active, peak atomic.Int32
	childStarted := make(chan string, 2)
	releaseChildren := make(chan struct{})

	child := func(name string) http.HandlerFunc {
		return func(w http.ResponseWriter, req *http.Request) {
			n := active.Add(1)
			for {
				p := peak.Load()
				if n <= p || peak.CompareAndSwap(p, n) {
					break
				}
			}
			defer active.Add(-1)

			// Hold the handler until the sibling has started so the two
			// dispatches are genuinely in flight at the same time.
			select {
			case childStarted <- name:
			case <-time.After(2 * time.Second):
				t.Errorf("timed out waiting for sibling subrequest")
				return
			}
			select {
			case <-releaseChildren:
			case <-req.Context().Done():
				return
			}
			w.Header().Set("X-Child", name)
			w.Write([]byte("body-" + name))
		}
	}

	r := NewRouter()
	r.Get("/one", child("one"))
	r.Get("/two", child("two"))
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		type result struct {
			name string
			resp *SubrequestResponse
			err  error
		}
		results := make(chan result, 2)
		for _, name := range []string{"one", "two"} {
			name := name
			go func() {
				resp, err := Subrequest(req, "GET", "/"+name, nil)
				results <- result{name: name, resp: resp, err: err}
			}()
		}

		// Only close the gate once both children are running.
		for i := 0; i < 2; i++ {
			select {
			case <-childStarted:
			case <-time.After(2 * time.Second):
				t.Fatal("children did not start in parallel")
			}
		}
		close(releaseChildren)

		var page strings.Builder
		for i := 0; i < 2; i++ {
			res := <-results
			if res.err != nil {
				t.Fatalf("subrequest %s: %v", res.name, res.err)
			}
			if got := res.resp.Header.Get("X-Child"); got != res.name {
				t.Fatalf("subrequest %s response mixed with %q", res.name, got)
			}
			page.WriteString(res.resp.String())
			page.WriteByte('\n')
		}
		w.Write([]byte(page.String()))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "body-one\nbody-two\n" && got != "body-two\nbody-one\n" {
		t.Fatalf("parallel bodies = %q", got)
	}
	if got := peak.Load(); got != 2 {
		t.Fatalf("peak concurrent subrequests = %d, want 2", got)
	}
}

func TestSubrequestBudgetSharedAcrossTree(t *testing.T) {
	var (
		mu   sync.Mutex
		errs []error
	)
	r := NewRouter()
	r.Get("/recurse", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/recurse", nil)
		if err != nil || resp.StatusCode >= 400 {
			mu.Lock()
			if err != nil {
				errs = append(errs, err)
			}
			mu.Unlock()
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		w.Write(resp.Body)
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/recurse", &SubrequestOptions{
			MaxRequests: 5,
			MaxDepth:    10,
		})
		if err != nil {
			mu.Lock()
			errs = append(errs, err)
			mu.Unlock()
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		if resp.StatusCode != http.StatusBadGateway {
			t.Fatalf("root subrequest status = %d, want 502", resp.StatusCode)
		}
		w.Write([]byte("page-ok"))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-ok" {
		t.Fatalf("page body = %q", got)
	}

	mu.Lock()
	defer mu.Unlock()
	if len(errs) != 1 {
		t.Fatalf("expected exactly one budget error, got %d: %v", len(errs), errs)
	}
	var limitErr *SubrequestLimitError
	if !errors.As(errs[0], &limitErr) {
		t.Fatalf("error is not a *SubrequestLimitError: %v", errs[0])
	}
	if limitErr.Kind != SubrequestLimitRequests {
		t.Fatalf("limit kind = %q, want %q", limitErr.Kind, SubrequestLimitRequests)
	}
	if !errors.Is(errs[0], ErrSubrequestLimitExceeded) {
		t.Fatalf("errors.Is(ErrSubrequestLimitExceeded) = false: %v", errs[0])
	}
}

func TestSubrequestDepthBudget(t *testing.T) {
	var (
		mu      sync.Mutex
		lastErr error
	)
	r := NewRouter()
	r.Get("/deep", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/deep", nil)
		if err != nil {
			mu.Lock()
			lastErr = err
			mu.Unlock()
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		if resp.StatusCode >= 400 {
			w.WriteHeader(resp.StatusCode)
			return
		}
		w.Write(resp.Body)
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/deep", &SubrequestOptions{
			MaxDepth:    3,
			MaxRequests: 100,
		})
		if err != nil {
			// The failure surfaces here because the chain stops at the
			// deepest level and unwinds as a 502.
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		w.Write([]byte("status=" + fmt.Sprint(resp.StatusCode)))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "status=502" {
		t.Fatalf("page body = %q", got)
	}

	mu.Lock()
	defer mu.Unlock()
	var limitErr *SubrequestLimitError
	if !errors.As(lastErr, &limitErr) {
		t.Fatalf("error is not a *SubrequestLimitError: %v", lastErr)
	}
	if limitErr.Kind != SubrequestLimitDepth {
		t.Fatalf("limit kind = %q, want %q", limitErr.Kind, SubrequestLimitDepth)
	}
	if limitErr.Depth != 4 || limitErr.Limit != 3 {
		t.Fatalf("depth=%d limit=%d, want depth=4 limit=3", limitErr.Depth, limitErr.Limit)
	}
}

func TestSubrequestParentCancellation(t *testing.T) {
	childStarted := make(chan struct{}, 1)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	r := NewRouter()
	r.Get("/slow", func(w http.ResponseWriter, req *http.Request) {
		childStarted <- struct{}{}
		<-req.Context().Done()
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		go func() {
			<-childStarted
			// Cancel the parent while the child is still executing.
			cancel()
		}()

		_, err := Subrequest(req, "GET", "/slow", nil)
		if err == nil {
			t.Fatal("expected cancellation error")
		}
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("error = %v, want context.Canceled", err)
		}
		w.Write([]byte("fragment-canceled"))
	})

	req := httptest.NewRequest("GET", "/page", nil).WithContext(ctx)
	rec := serveSubrequest(t, r, req)
	if got := rec.Body.String(); got != "fragment-canceled" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestDeadline(t *testing.T) {
	r := NewRouter()
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		_, err := Subrequest(req, "GET", "/frag", nil)
		if !errors.Is(err, context.DeadlineExceeded) {
			t.Fatalf("error = %v, want context.DeadlineExceeded", err)
		}
		w.Write([]byte("fragment-timeout"))
	})
	r.Get("/frag", func(w http.ResponseWriter, req *http.Request) {
		w.Write([]byte("too late"))
	})

	ctx, cancel := context.WithDeadline(context.Background(), time.Now().Add(-time.Second))
	defer cancel()
	req := httptest.NewRequest("GET", "/page", nil).WithContext(ctx)
	rec := serveSubrequest(t, r, req)
	if got := rec.Body.String(); got != "fragment-timeout" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestInheritsDeadline(t *testing.T) {
	deadline := time.Now().Add(time.Minute)
	r := NewRouter()
	r.Get("/frag", func(w http.ResponseWriter, req *http.Request) {
		got, ok := req.Context().Deadline()
		if !ok {
			w.Write([]byte("no-deadline"))
			return
		}
		if got.Equal(deadline) {
			w.Write([]byte("deadline-inherited"))
			return
		}
		w.Write([]byte("deadline-mismatch"))
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/frag", nil)
		if err != nil {
			t.Fatalf("subrequest: %v", err)
		}
		w.Write(resp.Body)
	})

	ctx, cancel := context.WithDeadline(context.Background(), deadline)
	defer cancel()
	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil).WithContext(ctx))
	if got := rec.Body.String(); got != "deadline-inherited" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestPanicIsRecoverable(t *testing.T) {
	r := NewRouter()
	r.Get("/panic/{part}", func(w http.ResponseWriter, req *http.Request) {
		if URLParam(req, "part") == "before" {
			w.Header().Set("X-Partial", "yes")
			w.WriteHeader(http.StatusAccepted)
			w.Write([]byte("partial-"))
		}
		panic("fragment exploded")
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		// A panic after writing keeps the committed status and partial body.
		resp, err := Subrequest(req, "GET", "/panic/before", nil)
		if err == nil {
			t.Fatal("expected panic error")
		}
		var panicErr *SubrequestPanicError
		if !errors.As(err, &panicErr) {
			t.Fatalf("error is not *SubrequestPanicError: %v", err)
		}
		if !errors.Is(err, ErrSubrequestPanic) {
			t.Fatalf("errors.Is(ErrSubrequestPanic) = false: %v", err)
		}
		if got, want := fmt.Sprint(panicErr.Value), "fragment exploded"; got != want {
			t.Fatalf("panic value = %q, want %q", got, want)
		}
		if resp.StatusCode != http.StatusAccepted {
			t.Fatalf("committed status = %d, want 202", resp.StatusCode)
		}
		if got := resp.Header.Get("X-Partial"); got != "yes" {
			t.Fatalf("X-Partial = %q", got)
		}
		if got := resp.String(); got != "partial-" {
			t.Fatalf("partial body = %q", got)
		}

		// A panic before any write defaults to 500.
		resp, err = Subrequest(req, "GET", "/panic/after", nil)
		if !errors.Is(err, ErrSubrequestPanic) {
			t.Fatalf("second subrequest error = %v", err)
		}
		if resp == nil || resp.StatusCode != http.StatusInternalServerError {
			t.Fatalf("status = %v, want 500", resp)
		}
		if got := resp.String(); got != "" {
			t.Fatalf("body = %q, want empty", got)
		}

		w.Write([]byte("page-survived-partial-failure"))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-survived-partial-failure" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestFlushAndUnsupportedInterfaces(t *testing.T) {
	r := NewRouter()
	r.Get("/stream", func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("X-Stream", "on")
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte("a"))
		w.(http.Flusher).Flush()
		w.Write([]byte("bc"))
		w.(http.Flusher).Flush()
		// A late WriteHeader must not change the committed status.
		w.WriteHeader(http.StatusInternalServerError)
		w.Write([]byte("de"))
	})

	r.Get("/hijack", func(w http.ResponseWriter, req *http.Request) {
		hj := w.(http.Hijacker)
		_, _, err := hj.Hijack()
		fmt.Fprintf(w, "hijack:%v\n", err)

		if ps, ok := w.(http.Pusher); ok {
			err := ps.Push("/asset.js", nil)
			fmt.Fprintf(w, "push:%v\n", err)
		}
	})

	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/stream", nil)
		if err != nil {
			t.Fatalf("stream subrequest: %v", err)
		}
		if resp.StatusCode != http.StatusCreated {
			t.Fatalf("status = %d, want 201", resp.StatusCode)
		}
		if got := resp.Header.Get("X-Stream"); got != "on" {
			t.Fatalf("X-Stream = %q", got)
		}
		if !resp.Flushed {
			t.Fatal("Flushed = false")
		}
		if want := []string{"a", "bc"}; !slices.EqualFunc(resp.Chunks, want, func(chunk []byte, s string) bool { return string(chunk) == s }) {
			t.Fatalf("chunks = %#v, want %#v", resp.Chunks, want)
		}
		if got := resp.String(); got != "abcde" {
			t.Fatalf("body = %q", got)
		}

		resp, err = Subrequest(req, "GET", "/hijack", nil)
		if err != nil {
			t.Fatalf("hijack subrequest: %v", err)
		}
		if !strings.Contains(resp.String(), "hijack:chi: subrequest does not support Hijack") {
			t.Fatalf("hijack result = %q", resp.String())
		}
		if !strings.Contains(resp.String(), "push:chi: subrequest does not support Push") {
			t.Fatalf("push result = %q", resp.String())
		}

		w.Write([]byte("page-ok"))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-ok" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestTrailer(t *testing.T) {
	r := NewRouter()
	r.Get("/trailer", func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("Trailer", "X-Checksum, X-Count")
		w.WriteHeader(http.StatusOK)
		w.Write([]byte("payload"))
		w.Header().Set("X-Checksum", "abc")
		w.Header().Set(http.TrailerPrefix+"X-Count", "7")
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/trailer", nil)
		if err != nil {
			t.Fatalf("subrequest: %v", err)
		}
		if got := resp.Trailer.Get("X-Checksum"); got != "abc" {
			t.Fatalf("trailer X-Checksum = %q", got)
		}
		if got := resp.Trailer.Get("X-Count"); got != "7" {
			t.Fatalf("trailer X-Count = %q", got)
		}
		if got := resp.Header.Get(http.TrailerPrefix + "X-Count"); got != "" {
			t.Fatalf("trailer prefix leaked into headers: %q", got)
		}
		httpResp := resp.HTTPResponse()
		if got := httpResp.Trailer.Get("X-Checksum"); got != "abc" {
			t.Fatalf("HTTPResponse trailer = %q", got)
		}
		if got := httpResp.Header.Get("X-Checksum"); got != "" {
			t.Fatalf("trailer leaked into HTTPResponse header: %q", got)
		}
		w.Write([]byte("page-ok"))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-ok" {
		t.Fatalf("page body = %q", got)
	}
}

func TestSubrequestNotRouted(t *testing.T) {
	req := httptest.NewRequest("GET", "/", nil)
	resp, err := Subrequest(req, "GET", "/x", nil)
	if resp != nil {
		t.Fatalf("response = %v, want nil", resp)
	}
	if !errors.Is(err, ErrSubrequestNotRouted) {
		t.Fatalf("error = %v, want ErrSubrequestNotRouted", err)
	}
}

func TestSubrequestNotFoundAndMethodNotAllowed(t *testing.T) {
	r := NewRouter()
	r.Get("/known", func(w http.ResponseWriter, req *http.Request) {
		w.Write([]byte("known"))
	})
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		resp, err := Subrequest(req, "GET", "/missing", nil)
		if err != nil {
			t.Fatalf("missing route subrequest: %v", err)
		}
		if resp.StatusCode != http.StatusNotFound {
			t.Fatalf("status = %d, want 404", resp.StatusCode)
		}

		resp, err = Subrequest(req, "DELETE", "/known", nil)
		if err != nil {
			t.Fatalf("method-not-allowed subrequest: %v", err)
		}
		if resp.StatusCode != http.StatusMethodNotAllowed {
			t.Fatalf("status = %d, want 405", resp.StatusCode)
		}
		if got := resp.Header.Get("Allow"); got != http.MethodGet {
			t.Fatalf("Allow = %q, want %q", got, http.MethodGet)
		}
		w.Write([]byte("page-ok"))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-ok" {
		t.Fatalf("page body = %q", got)
	}
}

// TestMuxSubrequest verifies the explicit router entry point works even for a
// request that was never routed by chi.
func TestMuxSubrequest(t *testing.T) {
	r := NewRouter()
	r.Get("/frag", func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("X-Frag", "yes")
		w.WriteHeader(http.StatusTeapot)
		w.Write([]byte("frag"))
	})

	resp, err := r.Subrequest(httptest.NewRequest("GET", "/", nil), "get", "/frag", &SubrequestOptions{
		MaxRequests: 1,
		MaxDepth:    1,
	})
	if err != nil {
		t.Fatalf("subrequest: %v", err)
	}
	if resp.Status() != http.StatusTeapot {
		t.Fatalf("Status() = %d, want 418", resp.Status())
	}
	if got := resp.String(); got != "frag" {
		t.Fatalf("String() = %q", got)
	}
	if got := resp.Header.Get("X-Frag"); got != "yes" {
		t.Fatalf("X-Frag = %q", got)
	}

	// Budgets are per call tree: a second, unrelated root call gets its own
	// tree and is not charged against the first.
	resp2, err := r.Subrequest(httptest.NewRequest("GET", "/", nil), "GET", "/frag", &SubrequestOptions{
		MaxRequests: 1,
	})
	if err != nil {
		t.Fatalf("second independent subrequest: %v", err)
	}
	if resp2.StatusCode != http.StatusTeapot {
		t.Fatalf("second subrequest status = %d", resp2.StatusCode)
	}

	// A nil request or nil router is rejected without panicking.
	if _, err := r.Subrequest(nil, "GET", "/frag", nil); !errors.Is(err, ErrSubrequestInvalidRequest) {
		t.Fatalf("nil request error = %v", err)
	}
	var nilMux *Mux
	if _, err := nilMux.Subrequest(httptest.NewRequest("GET", "/", nil), "GET", "/frag", nil); !errors.Is(err, ErrSubrequestNotRouted) {
		t.Fatalf("nil mux error = %v", err)
	}
}

func TestSubrequestBadMethod(t *testing.T) {
	r := NewRouter()
	r.Get("/page", func(w http.ResponseWriter, req *http.Request) {
		_, err := Subrequest(req, "NOT-A-METHOD", "/frag", nil)
		if !errors.Is(err, ErrSubrequestInvalidRequest) {
			t.Fatalf("error = %v, want ErrSubrequestInvalidRequest", err)
		}
		w.Write([]byte("page-ok"))
	})
	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/page", nil))
	if got := rec.Body.String(); got != "page-ok" {
		t.Fatalf("page body = %q", got)
	}
}

// TestSubrequestPageComposition demonstrates the intended use: a page handler
// composes several internal endpoints in-process and gracefully degrades when
// one fragment fails. No TCP listener is involved.
func TestSubrequestPageComposition(t *testing.T) {
	r := NewRouter()
	r.Get("/widgets/header", func(w http.ResponseWriter, req *http.Request) {
		w.Write([]byte("<header>hi</header>"))
	})
	r.Get("/widgets/feed", func(w http.ResponseWriter, req *http.Request) {
		w.WriteHeader(http.StatusBadGateway)
		w.Write([]byte("upstream down"))
	})
	r.Get("/widgets/stock", func(w http.ResponseWriter, req *http.Request) {
		panic("inventory service crash")
	})
	r.Get("/widgets/footer", func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("Trailer", "X-More")
		w.WriteHeader(http.StatusOK)
		w.Write([]byte("<footer>bye</footer>"))
		w.Header().Set("X-More", "1")
	})
	r.Get("/dashboard", func(w http.ResponseWriter, req *http.Request) {
		type part struct {
			name string
			resp *SubrequestResponse
			err  error
		}
		parts := []string{"header", "feed", "stock", "footer"}
		results := make(chan part, len(parts))
		for _, name := range parts {
			name := name
			go func() {
				resp, err := Subrequest(req, "GET", "/widgets/"+name, nil)
				results <- part{name: name, resp: resp, err: err}
			}()
		}

		var page strings.Builder
		page.WriteString("<html><body>")
		for range parts {
			p := <-results
			page.WriteString("<section data-widget=\"" + p.name + "\">")
			switch {
			case p.err != nil:
				// Every failure is recognizable, so the page can fall back
				// per fragment instead of failing the whole page.
				page.WriteString("unavailable")
			case p.resp.StatusCode >= 500:
				page.WriteString("unavailable")
			default:
				page.WriteString(p.resp.String())
			}
			page.WriteString("</section>")
		}
		page.WriteString("</body></html>")
		w.WriteHeader(http.StatusOK)
		w.Write([]byte(page.String()))
	})

	rec := serveSubrequest(t, r, httptest.NewRequest("GET", "/dashboard", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("page status = %d, want 200", rec.Code)
	}
	body := rec.Body.String()
	for _, want := range []string{
		"<header>hi</header>",
		"<footer>bye</footer>",
		`<section data-widget="feed">unavailable</section>`,
		`<section data-widget="stock">unavailable</section>`,
	} {
		if !strings.Contains(body, want) {
			t.Fatalf("body missing %q: %s", want, body)
		}
	}
}
