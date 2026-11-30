package tasksupport

import (
	"bytes"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/unrolled/secure"
	"github.com/unrolled/secure/task_support/taskcheck"
)

const (
	coopHeader = "Cross-Origin-Opener-Policy"
	coepHeader = "Cross-Origin-Embedder-Policy"
	corpHeader = "Cross-Origin-Resource-Policy"
)

// commitSnapshot records the exact status code and header map state at one
// WriteHeader call. Headers are cloned, so later mutations cannot rewrite history.
type commitSnapshot struct {
	code    int
	headers http.Header
}

// snapshotWriter is a fully in-memory http.ResponseWriter that records every
// provisional and final commit. It deliberately does not implement http.Flusher
// or http.Hijacker so that middleware wrapping can be checked against a writer
// with no streaming capabilities.
type snapshotWriter struct {
	headers   http.Header
	commits   []commitSnapshot
	body      bytes.Buffer
	committed bool
}

func newSnapshotWriter() *snapshotWriter {
	return &snapshotWriter{headers: make(http.Header)}
}

func (w *snapshotWriter) Header() http.Header { return w.headers }

func (w *snapshotWriter) WriteHeader(code int) {
	if w.committed {
		return
	}

	w.commits = append(w.commits, commitSnapshot{code: code, headers: w.headers.Clone()})
	if code >= 200 {
		w.committed = true
	}
}

func (w *snapshotWriter) Write(p []byte) (int, error) {
	if !w.committed {
		w.WriteHeader(http.StatusOK)
	}

	return w.body.Write(p)
}

// flushSnapshotWriter adds http.Flusher on top of snapshotWriter. A flush before
// any explicit WriteHeader implicitly commits a 200, matching net/http behavior.
type flushSnapshotWriter struct {
	*snapshotWriter
	flushes int
}

func newFlushSnapshotWriter() *flushSnapshotWriter {
	return &flushSnapshotWriter{snapshotWriter: newSnapshotWriter()}
}

func (w *flushSnapshotWriter) Flush() {
	if !w.committed {
		w.WriteHeader(http.StatusOK)
	}

	w.flushes++
}

func lockedOptions() secure.Options {
	return secure.Options{
		CrossOriginOpenerPolicy:     "same-origin",
		CrossOriginEmbedderPolicy:   "require-corp",
		CrossOriginResourcePolicy:   "same-origin",
		LockResponseSecurityHeaders: true,
	}
}

// invoke runs the same scenario through both public real-response entries.
func invoke(s *secure.Secure, useHandler bool, w http.ResponseWriter, r *http.Request, h http.HandlerFunc) {
	if useHandler {
		s.Handler(h).ServeHTTP(w, r)
	} else {
		s.HandlerFuncWithNext(w, r, h)
	}
}

// TestPolicyNormal covers the ordinary response paths: provisional 1xx followed by
// a final commit, a custom 401, streaming flushes, the no-body default response and
// the feature-disabled difference, on both Handler and HandlerFuncWithNext.
func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 103 Early Hints must pass through untouched; the lock is applied only to
		// the final 202 commit, regardless of downstream tampering in between.
		for _, useHandler := range []bool{true, false} {
			w := newSnapshotWriter()
			r := httptest.NewRequest(http.MethodGet, "https://docs.example/page", nil)
			downstream := http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				w.Header().Set("X-Application", "custom")
				w.Header().Add("Set-Cookie", "session=abc")
				w.Header().Set(coopHeader, "unsafe-none")
				w.Header().Del(coepHeader)
				w.WriteHeader(http.StatusEarlyHints)
				w.Header().Set(coopHeader, "unsafe-none")
				w.Header().Del(coepHeader)
				w.WriteHeader(http.StatusAccepted)
				_, _ = w.Write([]byte("ordinary body"))
			})

			invoke(secure.New(lockedOptions()), useHandler, w, r, downstream)

			c.Check(len(w.commits) == 2, "entry handler=%v: expected two commits, got %d", useHandler, len(w.commits))
			c.Check(w.commits[0].code == http.StatusEarlyHints, "entry handler=%v: first commit is 103", useHandler)
			c.Check(w.commits[1].code == http.StatusAccepted, "entry handler=%v: final commit keeps 202", useHandler)
			c.Check(w.commits[0].headers.Get(coopHeader) == "unsafe-none", "entry handler=%v: 103 keeps downstream COOP", useHandler)
			c.Check(w.commits[0].headers.Get(coepHeader) == "", "entry handler=%v: 103 keeps downstream COEP deletion", useHandler)
			c.Check(w.commits[1].headers.Get(coopHeader) == "same-origin", "entry handler=%v: final COOP locked", useHandler)
			c.Check(w.commits[1].headers.Get(coepHeader) == "require-corp", "entry handler=%v: final COEP locked", useHandler)
			c.Check(w.commits[1].headers.Get(corpHeader) == "same-origin", "entry handler=%v: final CORP locked", useHandler)
			c.Check(w.commits[1].headers.Get("X-Application") == "custom", "entry handler=%v: application header preserved", useHandler)
			c.Check(w.commits[1].headers.Get("Set-Cookie") == "session=abc", "entry handler=%v: Set-Cookie preserved", useHandler)
			c.Check(w.body.String() == "ordinary body", "entry handler=%v: response body preserved", useHandler)
		}

		// A custom 401 keeps its status and body while still receiving the lock.
		for _, useHandler := range []bool{true, false} {
			w := newSnapshotWriter()
			r := httptest.NewRequest(http.MethodGet, "https://docs.example/protected", nil)
			downstream := http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				w.Header().Set("X-Application", "custom")
				w.WriteHeader(http.StatusUnauthorized)
				_, _ = w.Write([]byte("unauthorized"))
			})

			invoke(secure.New(lockedOptions()), useHandler, w, r, downstream)

			c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusUnauthorized, "entry handler=%v: 401 status preserved", useHandler)
			c.Check(w.commits[0].headers.Get(coopHeader) == "same-origin", "entry handler=%v: 401 COOP locked", useHandler)
			c.Check(w.commits[0].headers.Get(coepHeader) == "require-corp", "entry handler=%v: 401 COEP locked", useHandler)
			c.Check(w.commits[0].headers.Get(corpHeader) == "same-origin", "entry handler=%v: 401 CORP locked", useHandler)
			c.Check(w.commits[0].headers.Get("X-Application") == "custom", "entry handler=%v: 401 application header preserved", useHandler)
			c.Check(w.body.String() == "unauthorized", "entry handler=%v: 401 body preserved", useHandler)
		}

		// A streaming flush is itself a first commit and must apply the policy.
		w := newFlushSnapshotWriter()
		r := httptest.NewRequest(http.MethodGet, "https://docs.example/stream", nil)
		downstream := http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			flusher, ok := w.(http.Flusher)
			c.Check(ok, "flush-capable writer still exposes http.Flusher downstream")
			w.Header().Set(coopHeader, "unsafe-none")
			flusher.Flush()
			_, _ = w.Write([]byte("chunk-1"))
			flusher.Flush()
			_, _ = w.Write([]byte("chunk-2"))
		})

		secure.New(lockedOptions()).Handler(downstream).ServeHTTP(w, r)

		c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusOK, "first flush commits exactly one 200")
		c.Check(w.commits[0].headers.Get(coopHeader) == "same-origin", "flush commit COOP locked")
		c.Check(w.commits[0].headers.Get(coepHeader) == "require-corp", "flush commit COEP locked")
		c.Check(w.commits[0].headers.Get(corpHeader) == "same-origin", "flush commit CORP locked")
		c.Check(w.flushes == 2, "both flushes are forwarded")
		c.Check(w.body.String() == "chunk-1chunk-2", "streamed body preserved")

		// A downstream that writes nothing still leaves the locked headers on the
		// eventual default response, without inventing a commit itself.
		for _, useHandler := range []bool{true, false} {
			w := newSnapshotWriter()
			r := httptest.NewRequest(http.MethodGet, "https://docs.example/empty", nil)
			downstream := http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				w.Header().Set("X-Application", "custom")
			})

			invoke(secure.New(lockedOptions()), useHandler, w, r, downstream)

			c.Check(len(w.commits) == 0, "entry handler=%v: no commit is fabricated", useHandler)
			c.Check(w.headers.Get(coopHeader) == "same-origin", "entry handler=%v: default response COOP prepared", useHandler)
			c.Check(w.headers.Get(coepHeader) == "require-corp", "entry handler=%v: default response COEP prepared", useHandler)
			c.Check(w.headers.Get(corpHeader) == "same-origin", "entry handler=%v: default response CORP prepared", useHandler)
			c.Check(w.headers.Get("X-Application") == "custom", "entry handler=%v: application header preserved", useHandler)
			c.Check(w.body.Len() == 0, "entry handler=%v: no body is fabricated", useHandler)
		}

		// With the option off, downstream tampering wins and the outer writer is
		// passed through unwrapped, preserving the legacy behavior.
		for _, useHandler := range []bool{true, false} {
			w := newSnapshotWriter()
			r := httptest.NewRequest(http.MethodGet, "https://docs.example/legacy", nil)
			sameWriter := false
			downstream := http.HandlerFunc(func(inner http.ResponseWriter, _ *http.Request) {
				sameWriter = inner == w
				inner.Header().Set(coopHeader, "unsafe-none")
				inner.Header().Del(coepHeader)
				inner.WriteHeader(http.StatusOK)
				_, _ = inner.Write([]byte("legacy body"))
			})

			options := lockedOptions()
			options.LockResponseSecurityHeaders = false
			invoke(secure.New(options), useHandler, w, r, downstream)

			c.Check(sameWriter, "entry handler=%v: writer is not wrapped when locking is off", useHandler)
			c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusOK, "entry handler=%v: legacy commit forwarded", useHandler)
			c.Check(w.commits[0].headers.Get(coopHeader) == "unsafe-none", "entry handler=%v: legacy COOP tampering survives", useHandler)
			c.Check(w.commits[0].headers.Get(coepHeader) == "", "entry handler=%v: legacy COEP deletion survives", useHandler)
			c.Check(w.body.String() == "legacy body", "entry handler=%v: legacy body preserved", useHandler)
		}
	})
}

// TestPolicyBoundary covers the edges: optional-interface capability probes, the
// middleware's own redirect and rejection responses, partially configured locks,
// no configured isolation headers, and spurious WriteHeader calls after commit.
func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Capability probes must reflect the outer writer's real abilities.
		for _, supportsFlush := range []bool{true, false} {
			var outer http.ResponseWriter
			if supportsFlush {
				outer = newFlushSnapshotWriter()
			} else {
				outer = newSnapshotWriter()
			}

			r := httptest.NewRequest(http.MethodGet, "https://docs.example/cap", nil)
			var sawFlusher, sawHijacker bool
			downstream := http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				_, sawFlusher = w.(http.Flusher)
				_, sawHijacker = w.(http.Hijacker)
				_, _ = w.Write([]byte("cap"))
			})

			secure.New(lockedOptions()).Handler(downstream).ServeHTTP(outer, r)

			c.Check(sawFlusher == supportsFlush, "flusher probe preserved: outer supports flush=%v, downstream saw %v", supportsFlush, sawFlusher)
			c.Check(!sawHijacker, "hijacker is never advertised by a writer that does not support it")
		}

		// The middleware's own SSL redirect keeps its 301 status and body and still
		// goes through the same final-commit locking rule.
		w := newSnapshotWriter()
		r := httptest.NewRequest(http.MethodGet, "http://docs.example/redirect", nil)
		downstreamCalled := false
		downstream := http.HandlerFunc(func(http.ResponseWriter, *http.Request) {
			downstreamCalled = true
		})

		options := lockedOptions()
		options.SSLRedirect = true
		secure.New(options).Handler(downstream).ServeHTTP(w, r)

		c.Check(!downstreamCalled, "downstream is not invoked on SSL redirect")
		c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusMovedPermanently, "redirect status 301 preserved")
		c.Check(w.commits[0].headers.Get("Location") == "https://docs.example/redirect", "redirect Location preserved")
		c.Check(w.commits[0].headers.Get(coopHeader) == "same-origin", "redirect COOP locked")
		c.Check(w.commits[0].headers.Get(coepHeader) == "require-corp", "redirect COEP locked")
		c.Check(w.commits[0].headers.Get(corpHeader) == "same-origin", "redirect CORP locked")
		c.Check(strings.Contains(w.body.String(), "Moved Permanently"), "redirect body preserved")

		// The custom bad-request handler keeps its own 409 status and body under the same rule.
		w = newSnapshotWriter()
		r = httptest.NewRequest(http.MethodGet, "https://docs.example/rejected", nil)
		options = lockedOptions()
		options.AllowRequestFunc = func(*http.Request) bool { return false }
		s := secure.New(options)
		s.SetBadRequestHandler(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			w.WriteHeader(http.StatusConflict)
			_, _ = w.Write([]byte("custom error"))
		}))
		s.Handler(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {})).ServeHTTP(w, r)

		c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusConflict, "bad-request 409 status preserved")
		c.Check(w.commits[0].headers.Get(coopHeader) == "same-origin", "bad-request COOP locked")
		c.Check(w.commits[0].headers.Get(coepHeader) == "require-corp", "bad-request COEP locked")
		c.Check(w.commits[0].headers.Get(corpHeader) == "same-origin", "bad-request CORP locked")
		c.Check(w.body.String() == "custom error", "bad-request body preserved")

		// Only explicitly configured headers are locked; the other two stay downstream-owned.
		w = newSnapshotWriter()
		r = httptest.NewRequest(http.MethodGet, "https://docs.example/partial", nil)
		downstream = http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			w.Header().Set(coopHeader, "unsafe-none")
			w.Header().Set(coepHeader, "credentialless")
			w.Header().Set(corpHeader, "cross-origin")
			w.WriteHeader(http.StatusOK)
		})

		secure.New(secure.Options{
			CrossOriginOpenerPolicy:     "same-origin",
			LockResponseSecurityHeaders: true,
		}).Handler(downstream).ServeHTTP(w, r)

		c.Check(w.commits[0].headers.Get(coopHeader) == "same-origin", "configured COOP is locked")
		c.Check(w.commits[0].headers.Get(coepHeader) == "credentialless", "unconfigured COEP is left alone")
		c.Check(w.commits[0].headers.Get(corpHeader) == "cross-origin", "unconfigured CORP is left alone")

		// Locking enabled with no isolation header configured is a plain pass-through.
		w = newSnapshotWriter()
		r = httptest.NewRequest(http.MethodGet, "https://docs.example/none", nil)
		sameWriter := false
		downstream = http.HandlerFunc(func(inner http.ResponseWriter, _ *http.Request) {
			sameWriter = inner == w
			inner.WriteHeader(http.StatusOK)
		})

		secure.New(secure.Options{LockResponseSecurityHeaders: true}).Handler(downstream).ServeHTTP(w, r)

		c.Check(sameWriter, "writer is not wrapped without any configured isolation header")
		c.Check(len(w.commits) == 1 && w.commits[0].code == http.StatusOK, "plain response still commits")
		c.Check(w.commits[0].headers.Get(coopHeader) == "", "no COOP is invented")
		c.Check(w.commits[0].headers.Get(coepHeader) == "", "no COEP is invented")
		c.Check(w.commits[0].headers.Get(corpHeader) == "", "no CORP is invented")

		// Extra WriteHeader calls after the final commit, including further 1xx, are ignored.
		w = newSnapshotWriter()
		r = httptest.NewRequest(http.MethodGet, "https://docs.example/repeated", nil)
		downstream = http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			w.WriteHeader(http.StatusEarlyHints)
			w.WriteHeader(http.StatusOK)
			w.WriteHeader(http.StatusInternalServerError)
			w.WriteHeader(http.StatusEarlyHints)
		})

		secure.New(lockedOptions()).Handler(downstream).ServeHTTP(w, r)

		c.Check(len(w.commits) == 2, "only the 103 and the first final commit are recorded")
		c.Check(w.commits[0].code == http.StatusEarlyHints && w.commits[1].code == http.StatusOK, "commit order is 103 then 200")
		c.Check(w.commits[1].headers.Get(coopHeader) == "same-origin", "final commit carries the lock")
	})
}
