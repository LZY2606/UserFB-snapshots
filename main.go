// Command manual-search serves the manual reading application:
// the static web shell (web/) and several local HTML manuals (manuals/).
//
// All assets are embedded into the binary, so the server can be started from
// any working directory with:
//
//	go run .            # defaults to http://127.0.0.1:8080
//	ADDR=:9090 go run .
//	go build -o manual-search . && ./manual-search
package main

import (
	"embed"
	"encoding/json"
	"io/fs"
	"log"
	"net/http"
	"os"
	"time"
)

//go:embed web manuals
var assets embed.FS

func main() {
	addr := os.Getenv("ADDR")
	if addr == "" {
		addr = "127.0.0.1:8080"
	}

	srv := &http.Server{
		Addr:              addr,
		Handler:           logging(routes()),
		ReadHeaderTimeout: 10 * time.Second,
	}

	log.Printf("手册查找应用已启动: http://%s/  (Ctrl+C 停止)", addr)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("server error: %v", err)
	}
}

// routes 组装全部路由；独立出来便于 go test 用 httptest.NewRecorder 验证，
// 不需要绑定真实端口。
func routes() http.Handler {
	webSub, err := fs.Sub(assets, "web")
	if err != nil {
		log.Fatalf("web embed: %v", err)
	}
	manualSub, err := fs.Sub(assets, "manuals")
	if err != nil {
		log.Fatalf("manuals embed: %v", err)
	}

	mux := http.NewServeMux()

	// App shell assets: /static/app.js -> web/app.js, /static/styles.css ...
	mux.Handle("GET /static/", http.StripPrefix("/static/", http.FileServerFS(webSub)))

	// Local HTML manuals, served as real files over HTTP.
	mux.Handle("GET /manuals/", http.StripPrefix("/manuals/", http.FileServerFS(manualSub)))

	// Manifest consumed by the sidebar document list.
	mux.HandleFunc("GET /api/manuals", func(w http.ResponseWriter, r *http.Request) {
		data, err := assets.ReadFile("manuals/index.json")
		if err != nil {
			http.Error(w, "manual manifest missing", http.StatusInternalServerError)
			return
		}
		var payload any
		if err := json.Unmarshal(data, &payload); err != nil {
			http.Error(w, "manual manifest invalid", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(data)
	})

	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		_, _ = w.Write([]byte("ok\n"))
	})

	// App entry point.
	mux.HandleFunc("GET /", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		data, err := assets.ReadFile("web/index.html")
		if err != nil {
			http.Error(w, "index missing", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(data)
	})

	return mux
}

func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		next.ServeHTTP(w, r)
		log.Printf("%s %s %s", r.Method, r.URL.RequestURI(), time.Since(start).Round(time.Millisecond))
	})
}
