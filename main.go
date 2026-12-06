// 移动视口锚定壳的本地静态服务，仅使用 Go 标准库。
//
// 启动：
//   go run .            # 默认监听 127.0.0.1:8080
//   go run . -addr :9000
//
// 路由：
//   GET /                应用壳页面（web/index.html）
//   GET /js/<file>       原生 ES 模块（页面以相对路径引用）
//   GET /styles.css      样式表
//   GET /static/<file>   同上资源的 /static 别名
//   GET /api/health      健康检查
//   GET /api/meta        服务与页面元信息
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"time"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "HTTP 监听地址")
	webDir := flag.String("web", "web", "前端资源目录")
	flag.Parse()

	srv := &http.Server{
		Addr:              *addr,
		Handler:           logRequests(newMux(*webDir)),
		ReadHeaderTimeout: 5 * time.Second,
	}

	fmt.Fprintf(os.Stdout, "视口锚定移动壳已启动: http://%s/  (Ctrl-C 退出)\n", *addr)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("服务启动失败: %v", err)
	}
}

// newMux 独立于监听逻辑，便于用 httptest 在不绑定端口的情况下验证路由。
func newMux(webDir string) http.Handler {
	indexPath := filepath.Join(webDir, "index.html")
	mux := http.NewServeMux()

	mux.HandleFunc("/api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{
			"status": "ok",
			"time":   time.Now().Format(time.RFC3339),
		})
	})

	mux.HandleFunc("/api/meta", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{
			"app":       "viewport-anchor-shell",
			"viewDir":   webDir,
			"endpoints": []string{"/", "/styles.css", "/js/app-shell.mjs", "/js/viewport-engine.mjs", "/js/viewport-model.mjs", "/api/health"},
		})
	})

	mux.Handle("/static/", http.StripPrefix("/static/", http.FileServer(http.Dir(webDir))))
	// 页面使用相对路径，file:// 直开与 HTTP 服务行为一致
	mux.Handle("/js/", http.FileServer(http.Dir(webDir)))
	mux.HandleFunc("/styles.css", func(w http.ResponseWriter, r *http.Request) {
		http.ServeFile(w, r, filepath.Join(webDir, "styles.css"))
	})

	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		http.ServeFile(w, r, indexPath)
	})
	return mux
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetIndent("", "  ")
	if err := enc.Encode(v); err != nil {
		log.Printf("写响应失败: %v", err)
	}
}

func logRequests(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		sw := &statusWriter{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(sw, r)
		log.Printf("%s %s -> %d (%s)", r.Method, r.URL.Path, sw.status, time.Since(start).Round(time.Microsecond))
	})
}

type statusWriter struct {
	http.ResponseWriter
	status int
}

func (s *statusWriter) WriteHeader(code int) {
	s.status = code
	s.ResponseWriter.WriteHeader(code)
}
