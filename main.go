// Command manual-reader serves a small set of local HTML manuals and the
// native-JS search sidebar used by the manual reading application.
//
// The manual fragments under web/manuals are embedded into the binary so the
// server is a single self-contained executable. The search/highlight logic is
// implemented entirely with browser native APIs in web/*.mjs and web/app.js;
// no search library is used and the shipped manual HTML never contains
// pre-baked <mark> tags.
package main

import (
	"embed"
	"encoding/json"
	"io/fs"
	"log"
	"mime"
	"net/http"
	"os"
	"time"
)

//go:embed all:web
var webFS embed.FS

// ManualMeta is the metadata advertised by GET /api/manuals. File is relative
// to the embedded web root and is served by the static file handler.
type ManualMeta struct {
	ID      string `json:"id"`
	Title   string `json:"title"`
	File    string `json:"file"`
	Summary string `json:"summary"`
	Tags    string `json:"tags"`
}

// manuals is the controlled, same-origin manual corpus. Every entry has a
// matching HTML fragment under web/manuals.
var manuals = []ManualMeta{
	{
		ID:      "quickstart",
		Title:   "快速入门：查找侧栏",
		File:    "manuals/01-quickstart.html",
		Summary: "跨 strong/em/span 节点匹配、忽略重音、动态隐藏段落演示。",
		Tags:    "演示 · 跨标签 · 重音 · 隐藏段落",
	},
	{
		ID:      "accents",
		Title:   "重音与字素投影手册",
		File:    "manuals/02-accents.html",
		Summary: "NFD、组合标记剥离、ASCII 小写折叠的规则与反例。",
		Tags:    "NFD · 组合重音 · 大小写",
	},
	{
		ID:      "reference",
		Title:   "查找引擎参考",
		File:    "manuals/03-reference.html",
		Summary: "投影、不重叠匹配、原文映回、世代失效与选区保持的实现约定。",
		Tags:    "参考 · 映射 · 竞态",
	},
}

func main() {
	port := os.Getenv("PORT")
	if port == "" {
		port = "8080"
	}
	host := os.Getenv("HOST")
	if host == "" {
		host = "127.0.0.1"
	}
	addr := host + ":" + port

	srv := &http.Server{
		Addr:              addr,
		Handler:           logging(newHandler()),
		ReadHeaderTimeout: 10 * time.Second,
	}

	log.Printf("manual-reader listening on http://%s  (manuals: %d)", addr, len(manuals))
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("server error: %v", err)
	}
}

// newHandler builds the application HTTP handler: the JSON manual manifest,
// a per-id metadata route, and the embedded static web root.
func newHandler() http.Handler {
	// Module scripts must be served with a JavaScript MIME type or browsers
	// refuse to execute them under strict MIME checking.
	_ = mime.AddExtensionType(".mjs", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".js", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".html", "text/html; charset=utf-8")
	_ = mime.AddExtensionType(".css", "text/css; charset=utf-8")

	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/manuals", func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		if err := json.NewEncoder(w).Encode(manuals); err != nil {
			log.Printf("encode manuals: %v", err)
		}
	})

	mux.HandleFunc("GET /api/manuals/{id}", func(w http.ResponseWriter, r *http.Request) {
		id := r.PathValue("id")
		for _, m := range manuals {
			if m.ID == id {
				w.Header().Set("Content-Type", "application/json; charset=utf-8")
				_ = json.NewEncoder(w).Encode(m)
				return
			}
		}
		http.Error(w, `{"error":"manual not found"}`, http.StatusNotFound)
	})

	webSub, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("embedded web fs: %v", err)
	}
	// Everything else (/, /app.js, /search-core.mjs, /styles.css,
	// /manuals/*.html) is served from the embedded web root.
	mux.Handle("GET /", http.FileServer(http.FS(webSub)))

	return mux
}

// logging is a tiny request logger that keeps the server output readable.
func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		sw := &statusWriter{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(sw, r)
		log.Printf("%s %s -> %d (%s)", r.Method, r.URL.RequestURI(), sw.status, time.Since(start).Round(time.Millisecond))
	})
}

type statusWriter struct {
	http.ResponseWriter
	status int
}

func (w *statusWriter) WriteHeader(code int) {
	w.status = code
	w.ResponseWriter.WriteHeader(code)
}
