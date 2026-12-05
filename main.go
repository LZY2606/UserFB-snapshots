// Command lrlab is a local LR(1)/LALR construction and parsing laboratory.
//
// Default mode serves the native-JS page and JSON API on 127.0.0.1:8787.
// The "stdio" subcommand exposes the same Service methods as line-delimited
// JSON-RPC on stdin/stdout (used by test/checks.mjs in locked sandboxes).
package main

import (
	"embed"
	"errors"
	"flag"
	"io/fs"
	"log"
	"net/http"
	"os"
	"time"
)

//go:embed all:web
var webEmbed embed.FS

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "HTTP listen address")
	flag.Parse()

	if flag.NArg() > 0 && flag.Arg(0) == "stdio" {
		runStdio(newService())
		return
	}
	if p := os.Getenv("PORT"); p != "" {
		*addr = "127.0.0.1:" + p
	}

	svc := newService()
	srv := &http.Server{
		Addr:              *addr,
		Handler:           logging(newMux(svc)),
		ReadHeaderTimeout: 10 * time.Second,
	}
	log.Printf("LR(1) → LALR 合并冲突实验室已启动：http://%s", *addr)
	log.Printf("API: POST /api/analyze | POST /api/parse/start | POST /api/parse/step | GET /api/examples")
	if err := srv.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}

// newMux wires the JSON API and the embedded native-JS page.
//
// Patterns are registered without the Go 1.22 method prefix so the same
// routing works under both the legacy ServeMux semantics (selected when
// go.mod declares go <= 1.21) and the modern one; method enforcement is
// done explicitly by methodOnly.
func newMux(svc *Service) http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/api/examples", methodOnly(http.MethodGet, svc.handleExamples))
	mux.HandleFunc("/api/analyze", methodOnly(http.MethodPost, svc.handleAnalyze))
	mux.HandleFunc("/api/parse/start", methodOnly(http.MethodPost, svc.handleParseStart))
	mux.HandleFunc("/api/parse/step", methodOnly(http.MethodPost, svc.handleParseStep))

	webSub, err := fs.Sub(webEmbed, "web")
	if err != nil {
		log.Fatal(err)
	}
	mux.Handle("/", http.FileServer(http.FS(webSub)))
	return mux
}

// methodOnly rejects requests using a different HTTP method with 405.
func methodOnly(method string, h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.Method != method {
			w.Header().Set("Allow", method)
			writeAPIError(w, http.StatusMethodNotAllowed, "该端点只接受 "+method)
			return
		}
		h(w, r)
	}
}
