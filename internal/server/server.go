// Package server 组装 Go 侧 HTTP 服务：静态前端（go:embed）、手势配置持久化、
// 合成脚本库持久化，以及基于 Go 移植仲裁器的服务端重放。
package server

import (
	"encoding/json"
	"log"
	"net/http"
	"strings"

	"gesturelab/internal/config"
	"gesturelab/internal/gesture"
	"gesturelab/internal/script"
	"gesturelab/web"
)

// New 构建应用处理器。dataDir 存放 config.json 与 scripts/。
func New(dataDir string) (http.Handler, error) {
	cfgStore, err := config.NewStore(dataDir)
	if err != nil {
		return nil, err
	}
	scriptStore, err := script.NewStore(dataDir, web.FS)
	if err != nil {
		return nil, err
	}

	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "gesture-arbitration-lab"})
	})

	mux.HandleFunc("GET /api/config", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, cfgStore.Get())
	})

	saveConfig := func(w http.ResponseWriter, r *http.Request) {
		var c config.Config
		if err := decodeJSON(w, r, &c); err != nil {
			writeError(w, http.StatusBadRequest, "配置解析失败: "+err.Error())
			return
		}
		saved, err := cfgStore.Update(c)
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		log.Printf("config saved: threshold=%d pinch=%d tie=%s", saved.Threshold, saved.PinchThreshold, saved.TieBreak)
		writeJSON(w, http.StatusOK, saved)
	}
	mux.HandleFunc("PUT /api/config", saveConfig)
	mux.HandleFunc("POST /api/config", saveConfig)

	mux.HandleFunc("GET /api/scripts", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"scripts": scriptStore.List()})
	})

	mux.HandleFunc("GET /api/scripts/{id}", func(w http.ResponseWriter, r *http.Request) {
		id := r.PathValue("id")
		sc, ok := scriptStore.Get(id)
		if !ok {
			writeError(w, http.StatusNotFound, "脚本不存在: "+id)
			return
		}
		writeJSON(w, http.StatusOK, sc)
	})

	mux.HandleFunc("POST /api/scripts", func(w http.ResponseWriter, r *http.Request) {
		var sc gesture.Script
		if err := decodeJSON(w, r, &sc); err != nil {
			writeError(w, http.StatusBadRequest, "脚本解析失败: "+err.Error())
			return
		}
		saved, err := scriptStore.Save(sc)
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		log.Printf("script saved: id=%s name=%s steps=%d", saved.ID, saved.Name, len(saved.Steps))
		writeJSON(w, http.StatusCreated, saved)
	})

	mux.HandleFunc("POST /api/replay", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ID     string          `json:"id"`
			Script *gesture.Script `json:"script"`
		}
		if err := decodeJSON(w, r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "请求解析失败: "+err.Error())
			return
		}
		var sc gesture.Script
		switch {
		case req.Script != nil:
			sc = *req.Script
			if err := script.Validate(sc); err != nil {
				writeError(w, http.StatusBadRequest, err.Error())
				return
			}
		case strings.TrimSpace(req.ID) != "":
			got, ok := scriptStore.Get(req.ID)
			if !ok {
				writeError(w, http.StatusNotFound, "脚本不存在: "+req.ID)
				return
			}
			sc = got
		default:
			writeError(w, http.StatusBadRequest, "需要提供 id 或 script")
			return
		}
		trace := gesture.Replay(sc)
		writeJSON(w, http.StatusOK, trace)
	})

	// 静态前端（embed.FS 根即 web/ 目录：index.html、app.js、gesture/、scripts/）。
	mux.Handle("GET /", http.FileServerFS(web.FS))

	return requestLog(mux), nil
}

type statusRecorder struct {
	http.ResponseWriter
	status int
}

func (r *statusRecorder) WriteHeader(code int) {
	r.status = code
	r.ResponseWriter.WriteHeader(code)
}

func requestLog(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rec := &statusRecorder{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(rec, r)
		if strings.HasPrefix(r.URL.Path, "/api/") {
			log.Printf("%s %s -> %d", r.Method, r.URL.Path, rec.status)
		}
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"error": msg})
}

func decodeJSON(w http.ResponseWriter, r *http.Request, dst any) error {
	dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20))
	return dec.Decode(dst)
}
