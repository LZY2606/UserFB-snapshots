package main

import (
	"bytes"
	"fmt"
	"github.com/unrolled/secure"
	"net/http"
	"net/http/httptest"
)

const key = "Cross-Origin-Opener-Policy"

type traceWriter struct {
	headers http.Header
	commits []http.Header
	codes   []int
	body    bytes.Buffer
	final   bool
}

func (t *traceWriter) Header() http.Header { return t.headers }
func (t *traceWriter) WriteHeader(code int) {
	if t.final {
		return
	}
	t.codes = append(t.codes, code)
	t.commits = append(t.commits, t.headers.Clone())
	if code >= 200 {
		t.final = true
	}
}
func (t *traceWriter) Write(p []byte) (int, error) {
	if !t.final {
		t.WriteHeader(http.StatusOK)
	}
	return t.body.Write(p)
}
func must(ok bool, label string) {
	if !ok {
		panic("response boundary: " + label)
	}
}
func main() {
	downstream := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("X-Application", "custom")
		w.WriteHeader(http.StatusEarlyHints)
		w.Header().Set(key, "unsafe-none")
		w.Header().Del("Cross-Origin-Embedder-Policy")
		w.WriteHeader(http.StatusAccepted)
		_, _ = w.Write([]byte("ordinary body"))
	})
	for _, enabled := range []bool{true, false} {
		for _, handlerEntry := range []bool{true, false} {
			c := secure.New(secure.Options{CrossOriginOpenerPolicy: "same-origin", CrossOriginEmbedderPolicy: "require-corp", LockResponseSecurityHeaders: enabled})
			w := &traceWriter{headers: make(http.Header)}
			r := httptest.NewRequest("GET", "https://docs.example/page", nil)
			if handlerEntry {
				c.Handler(downstream).ServeHTTP(w, r)
			} else {
				c.HandlerFuncWithNext(w, r, downstream)
			}
			must(len(w.codes) == 2 && w.codes[0] == 103 && w.codes[1] == 202, "both statuses forwarded")
			sent := w.commits[1]
			must(sent.Get("X-Application") == "custom" && w.body.String() == "ordinary body", "preserve application response")
			if enabled {
				must(sent.Get(key) == "same-origin" && sent.Get("Cross-Origin-Embedder-Policy") == "require-corp", "lock configured headers before final status")
			} else {
				must(sent.Get(key) == "unsafe-none" && sent.Get("Cross-Origin-Embedder-Policy") == "", "legacy option still off")
			}
		}
	}
	fmt.Println("SECURE_COMMIT two entries and final-response rule bound")
}
