// Package httpapi 暴露组件树应用的 HTTP 接口。
// 所有写操作走 POST /api 的统一 JSON 请求；静态前端通过 go:embed 内嵌，
// 因此整个应用是单个二进制文件。
package httpapi

import (
	"encoding/json"
	"io/fs"
	"net/http"

	"component-tree/internal/service"
)

// Handler 组装应用服务与静态资源。
type Handler struct {
	svc    *service.Service
	assets fs.FS
}

// New 创建 Handler。assets 通常是内嵌的 web 目录子文件系统。
func New(svc *service.Service, assets fs.FS) *Handler {
	return &Handler{svc: svc, assets: assets}
}

// Mux 返回注册好路由的 http.Handler。
func (h *Handler) Mux() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/api", h.handleAPI)
	mux.HandleFunc("/healthz", func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_, _ = w.Write([]byte(`{"ok":true}`))
	})
	mux.Handle("/", http.FileServer(http.FS(h.assets)))
	return mux
}

func (h *Handler) handleAPI(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, `{"error":"method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}
	var req service.Request
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeError(w, http.StatusBadRequest, "bad request: "+err.Error())
		return
	}
	result, err := h.svc.Handle(req)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "result": result})
}

func writeError(w http.ResponseWriter, status int, msg string) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": false, "error": msg})
}
