// Command rule-review is a local decision-table review application.
//
// Two modes share the same analysis core:
//
//	rule-review            start the browser HTTP server (default :8787)
//	rule-review analyze    read a ReviewRequest JSON on stdin, write Report JSON
//
// The CLI mode exists so test/checks.mjs exercises the real Go implementation
// without needing a TCP port.
package main

import (
	"embed"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"log"
	"mime"
	"net"
	"net/http"
	"os"
	"strings"

	"rule-review/internal/analyze"
)

//go:embed materials/table.json
var defaultTableJSON []byte

//go:embed web
var webFS embed.FS

func main() {
	args := os.Args[1:]
	if len(args) > 0 && args[0] == "analyze" {
		os.Exit(runCLI(os.Stdin, os.Stdout, os.Stderr))
	}

	addr := "127.0.0.1:8787"
	fs := flag.NewFlagSet("rule-review", flag.ContinueOnError)
	fs.StringVar(&addr, "addr", addr, "listen address (use 127.0.0.1:0 for a random port)")
	_ = fs.Parse(args)
	if envPort := os.Getenv("PORT"); envPort != "" && !flagPassed(args, "addr") {
		addr = "127.0.0.1:" + envPort
	}
	if err := runServer(addr); err != nil {
		log.Fatal(err)
	}
}

func flagPassed(args []string, name string) bool {
	for _, a := range args {
		if a == "-"+name || a == "--"+name || strings.HasPrefix(a, "--"+name+"=") || strings.HasPrefix(a, "-"+name+"=") {
			return true
		}
	}
	return false
}

// runCLI reads one review request and writes the report. Exit code is 0 on a
// successful analysis; validation failures emit an error JSON object and exit 1.
func runCLI(in io.Reader, out io.Writer, errOut io.Writer) int {
	body, err := io.ReadAll(io.LimitReader(in, analyze.MaxRequestBody))
	if err != nil {
		fmt.Fprintf(errOut, "read stdin: %v\n", err)
		return 2
	}
	var req analyze.ReviewRequest
	if err := json.Unmarshal(body, &req); err != nil {
		writeError(out, "bad_request", []analyze.Issue{{Where: "request", Message: "请求 JSON 解析失败: " + err.Error()}})
		return 2
	}
	rep, issues := analyze.Review(req.Table, req.Partial)
	if len(issues) > 0 {
		writeError(out, "invalid_table_or_partial", issues)
		return 1
	}
	enc := json.NewEncoder(out)
	enc.SetIndent("", "  ")
	if err := enc.Encode(rep); err != nil {
		fmt.Fprintf(errOut, "encode report: %v\n", err)
		return 2
	}
	return 0
}

func writeError(out io.Writer, code string, issues []analyze.Issue) {
	_ = json.NewEncoder(out).Encode(map[string]any{"error": code, "details": issues})
}

// NewMux builds the HTTP handler; tests call it directly with httptest
// recorder so no listening socket is required.
func NewMux() http.Handler {
	// Ensure JS modules/scripts are served with a JavaScript MIME type.
	_ = mime.AddExtensionType(".js", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".mjs", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".css", "text/css; charset=utf-8")
	_ = mime.AddExtensionType(".json", "application/json; charset=utf-8")

	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/health", func(w http.ResponseWriter, _ *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "rule-review"})
	})
	mux.HandleFunc("GET /api/table", func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_, _ = w.Write(defaultTableJSON)
	})
	mux.HandleFunc("POST /api/review", handleReview)

	webSub, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("embedded web assets: %v", err)
	}
	mux.Handle("GET /", http.FileServer(http.FS(webSub)))
	return logRequests(mux)
}

func runServer(addr string) error {
	ln, err := net.Listen("tcp", addr)
	if err != nil {
		return fmt.Errorf("listen %s: %w (若沙箱禁止本地端口绑定，可在允许 sandbox.network.allowLocalBinding 后运行)", addr, err)
	}
	log.Printf("RULE_REVIEW_READY http://%s", ln.Addr().String())
	srv := &http.Server{
		Handler:           NewMux(),
		ReadHeaderTimeout: 10_000_000_000,
	}
	return srv.Serve(ln)
}

func handleReview(w http.ResponseWriter, r *http.Request) {
	r.Body = http.MaxBytesReader(w, r.Body, analyze.MaxRequestBody)
	dec := json.NewDecoder(r.Body)
	var req analyze.ReviewRequest
	if err := dec.Decode(&req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]any{
			"error":   "bad_request",
			"details": []analyze.Issue{{Where: "request", Message: "请求 JSON 解析失败: " + err.Error()}},
		})
		return
	}
	rep, issues := analyze.Review(req.Table, req.Partial)
	if len(issues) > 0 {
		code := "table_invalid"
		for _, is := range issues {
			if is.Where == "partial" {
				code = "partial_invalid"
				break
			}
		}
		writeJSON(w, http.StatusBadRequest, map[string]any{"error": code, "details": issues})
		return
	}
	writeJSON(w, http.StatusOK, rep)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func logRequests(h http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h.ServeHTTP(w, r)
	})
}
