// Command dom-event-debugger 启动教学用 DOM 事件调试器的本地会话服务：
// 内嵌并提供原生 JS 页面（web/），同时提供会话/工作区/录制轨迹的 JSON API。
//
// 用法：
//
//	go run .                 # 默认监听 127.0.0.1:8090，数据写入 ./data
//	ADDR=:9000 go run .      # 自定义监听地址
//	PORT=9000 go run .       # 或只指定端口（绑定 127.0.0.1）
//	DATA_DIR=/tmp/ded-data go run .
package main

import (
	"embed"
	"io/fs"
	"log"
	"net/http"
	"os"
	"path"
	"strings"
	"time"
)

//go:embed all:web
var webAssets embed.FS

func main() {
	addr := envOrDefault("ADDR", "")
	if addr == "" {
		if port := envOrDefault("PORT", ""); port != "" {
			addr = "127.0.0.1:" + port
		} else {
			addr = "127.0.0.1:8090"
		}
	}
	dataDir := envOrDefault("DATA_DIR", "data")

	store := NewStore(dataDir)
	handler := withMiddleware(NewServer(store))

	srv := &http.Server{
		Addr:              addr,
		Handler:           handler,
		ReadHeaderTimeout: 10 * time.Second,
	}
	log.Printf("DOM 事件传播调试器已启动: http://%s", addr)
	log.Printf("静态页面由内嵌 web/ 提供；会话数据目录: %s", dataDir)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("服务器启动失败: %v", err)
	}
}

func envOrDefault(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

// NewServer 组装全部路由；测试可直接把返回的 http.Handler 交给
// httptest.NewRecorder，无需真实端口绑定。
func NewServer(store *Store) http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", healthHandler)
	mux.HandleFunc("GET /api/sessions", store.handleList)
	mux.HandleFunc("POST /api/sessions", store.handleCreate)
	mux.HandleFunc("GET /api/sessions/{id}", store.handleGet)
	mux.HandleFunc("DELETE /api/sessions/{id}", store.handleDelete)
	mux.HandleFunc("PUT /api/sessions/{id}/workspace", store.handleWorkspace)
	mux.HandleFunc("POST /api/sessions/{id}/traces", store.handleAddTrace)
	mux.HandleFunc("GET /api/sessions/{id}/traces/{tid}", store.handleGetTrace)

	mux.Handle("/", webHandler())
	return mux
}

func webHandler() http.Handler {
	sub, err := fs.Sub(webAssets, "web")
	if err != nil {
		log.Fatalf("内嵌静态资源缺失: %v", err)
	}
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasPrefix(r.URL.Path, "/api/") {
			writeJSON(w, http.StatusNotFound, map[string]string{"error": "API 路径不存在: " + r.URL.Path})
			return
		}
		name := path.Clean(strings.TrimPrefix(r.URL.Path, "/"))
		if name == "." || name == "" {
			name = "index.html"
		}
		if strings.HasPrefix(name, "..") {
			http.NotFound(w, r)
			return
		}
		data, err := fs.ReadFile(sub, name)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", contentTypeFor(name))
		w.Header().Set("Cache-Control", "no-cache")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(data)
	})
}

func contentTypeFor(name string) string {
	switch strings.ToLower(path.Ext(name)) {
	case ".html", ".htm":
		return "text/html; charset=utf-8"
	case ".js", ".mjs":
		return "text/javascript; charset=utf-8"
	case ".css":
		return "text/css; charset=utf-8"
	case ".json":
		return "application/json; charset=utf-8"
	case ".svg":
		return "image/svg+xml"
	case ".png":
		return "image/png"
	case ".ico":
		return "image/x-icon"
	default:
		return "application/octet-stream"
	}
}

/* ---------------- 中间件 ---------------- */

type statusRecorder struct {
	http.ResponseWriter
	status int
}

func (r *statusRecorder) WriteHeader(code int) {
	r.status = code
	r.ResponseWriter.WriteHeader(code)
}

func withMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		rec := &statusRecorder{ResponseWriter: w, status: http.StatusOK}
		defer func() {
			if recov := recover(); recov != nil {
				log.Printf("panic: %v %s %s", recov, r.Method, r.URL.Path)
				writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "服务器内部错误"})
			}
			log.Printf("%s %s -> %d (%s)", r.Method, r.URL.Path, rec.status, time.Since(start).Round(time.Millisecond))
		}()
		next.ServeHTTP(rec, r)
	})
}
