// Command mobile-viewport-shell serves the mobile viewport-anchoring app shell
// (static assets embedded with go:embed) and receives verifiable adjustment
// receipts from the page's viewport model panel.
//
// Run:
//
//	go run .                 # http://127.0.0.1:8787
//	go run . -addr 0.0.0.0:8787   # same-LAN real phone testing
//
// Only the Go standard library is used.
package main

import (
	"embed"
	"encoding/json"
	"flag"
	"io/fs"
	"log"
	"net/http"
	"sync"
	"time"
)

//go:embed all:web
var webAssets embed.FS

// receiptStore keeps the latest adjustment receipts posted by the page.
// Every receipt is a complete trace: coordinate snapshot, plan, scroll writes
// and before/after caret rects, tagged with its observation source
// ("sim:replay" vs "real:visualViewport").
type receiptStore struct {
	mu       sync.Mutex
	nextSeq  int
	receipts []map[string]any
}

func (s *receiptStore) add(rec map[string]any) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.nextSeq++
	seq := s.nextSeq
	rec["seq"] = seq
	if _, ok := rec["receivedAt"]; !ok {
		rec["receivedAt"] = time.Now().UTC().Format(time.RFC3339Nano)
	}
	s.receipts = append(s.receipts, rec)
	if len(s.receipts) > 500 {
		s.receipts = s.receipts[len(s.receipts)-500:]
	}
	return seq
}

func (s *receiptStore) list() []map[string]any {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]map[string]any, len(s.receipts))
	copy(out, s.receipts)
	return out
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

// statusRecorder captures the status code for request logging.
type statusRecorder struct {
	http.ResponseWriter
	status int
}

func (r *statusRecorder) WriteHeader(code int) {
	r.status = code
	r.ResponseWriter.WriteHeader(code)
}

func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		rec := &statusRecorder{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(rec, r)
		log.Printf("%s %s -> %d (%s)", r.Method, r.URL.RequestURI(), rec.status, time.Since(start).Round(time.Millisecond))
	})
}

// newHandler builds the HTTP handler. It is separate from main so tests can
// exercise routing with httptest.ResponseRecorder without binding a port.
func newHandler(store *receiptStore) http.Handler {
	mux := http.NewServeMux()

	webSub, err := fs.Sub(webAssets, "web")
	if err != nil {
		log.Fatalf("embed web subtree: %v", err)
	}
	static := http.FileServer(http.FS(webSub))

	mux.HandleFunc("GET /api/health", func(w http.ResponseWriter, _ *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":         true,
			"service":    "mobile-viewport-shell",
			"time":       time.Now().UTC().Format(time.RFC3339),
			"receipts":   len(store.list()),
			"core":       "web/js/viewport-core.mjs",
		})
	})

	mux.HandleFunc("GET /api/receipts", func(w http.ResponseWriter, _ *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "receipts": store.list()})
	})

	mux.HandleFunc("POST /api/receipts", func(w http.ResponseWriter, r *http.Request) {
		defer r.Body.Close()
		dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20))
		var rec map[string]any
		if err := dec.Decode(&rec); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		seq := store.add(rec)
		source, _ := rec["source"].(string)
		reason, _ := rec["reason"].(string)
		target, _ := rec["targetId"].(string)
		log.Printf("RECEIPT seq=%d source=%s reason=%s target=%s writes=%v", seq, source, reason, target, rec["writes"])
		writeJSON(w, http.StatusCreated, map[string]any{"ok": true, "seq": seq})
	})

	// Everything else is the embedded static app (index.html, css, js).
	mux.HandleFunc("GET /", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-cache, must-revalidate")
		static.ServeHTTP(w, r)
	})

	return logging(mux)
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "TCP listen address (use 0.0.0.0:8787 for same-LAN phone access)")
	flag.Parse()

	store := &receiptStore{}
	srv := &http.Server{
		Addr:              *addr,
		Handler:           newHandler(store),
		ReadHeaderTimeout: 5 * time.Second,
	}

	log.Printf("mobile-viewport-shell: serving embedded web/ on http://%s", *addr)
	log.Printf("browser demo: open the URL, then use device emulation (390x844) or a real phone on the same LAN")
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("server error: %v", err)
	}
}
