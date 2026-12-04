// Command deadkey-studio 启动本地浏览器布局编辑器与 Go 校验服务。
//
//	go run ./server                 # 从仓库根目录运行，默认 http://127.0.0.1:8090
//	go run ./server -addr :9000 -web ./web
//
// 服务只绑定本机回环地址，不连接任何在线服务；前端静态资源与校验 API 同源提供。
package main

import (
	"encoding/json"
	"flag"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8090", "HTTP 监听地址（默认仅本机回环）")
	webDir := flag.String("web", "", "前端目录（默认自动探测 ./web 或 ../web，也可用 WEB_DIR 环境变量）")
	flag.Parse()

	dir := resolveWebDir(*webDir)
	if _, err := os.Stat(filepath.Join(dir, "index.html")); err != nil {
		log.Printf("警告：在 %s 下找不到 index.html，静态页面可能无法打开（请从仓库根目录启动或用 -web 指定）", dir)
	}

	mux := buildMux(dir)

	srv := &http.Server{
		Addr:    *addr,
		Handler: logRequests(mux),
	}
	log.Printf("死键布局编辑器已启动：http://%s  （前端目录 %s；校验接口 POST /api/validate）", *addr, dir)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatal(err)
	}
}

// buildMux 组装 API 路由与前端静态文件服务，便于测试直接用 ResponseRecorder 验证。
func buildMux(webDir string) http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/health", healthHandler)
	mux.HandleFunc("POST /api/validate", validateHandler)

	// 静态前端：对 .mjs/.js 显式给出 JavaScript MIME，避免不同平台 mime 表差异。
	fileServer := http.FileServer(http.Dir(webDir))
	mux.Handle("GET /", http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".mjs") || strings.HasSuffix(r.URL.Path, ".js") {
			w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
		}
		fileServer.ServeHTTP(w, r)
	}))
	return mux
}

func resolveWebDir(explicit string) string {
	if explicit != "" {
		return explicit
	}
	if env := os.Getenv("WEB_DIR"); env != "" {
		return env
	}
	candidates := []string{"web", "./web", "../web", "server/web"}
	for _, c := range candidates {
		if _, err := os.Stat(filepath.Join(c, "index.html")); err == nil {
			return c
		}
	}
	return "web"
}

func healthHandler(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "deadkey-validator", "version": "1"})
}

func validateHandler(w http.ResponseWriter, r *http.Request) {
	// 限制请求体 2 MiB，布局表很小。
	r.Body = http.MaxBytesReader(w, r.Body, 2<<20)
	var layout Layout
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(&layout); err != nil {
		writeJSON(w, http.StatusBadRequest, &Report{
			Valid: false,
			Findings: []Finding{{
				Code: "bad-json", Severity: "error",
				Message: "请求体不是合法的布局 JSON：" + err.Error(),
			}},
		})
		return
	}
	report := ValidateLayout(&layout)
	writeJSON(w, http.StatusOK, report)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func logRequests(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		next.ServeHTTP(w, r)
		log.Printf("%s %s", r.Method, r.URL.Path)
	})
}
