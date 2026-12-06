package debuglab

import (
	"encoding/json"
	"io"
	"io/fs"
	"net/http"
	"strings"
	"sync"
)

// Server 是浏览器界面与 Go 调试核心之间的 JSON over HTTP 层。
// 浏览器端只做编辑与渲染；所有解析、执行、版本与断点语义都在这里。
type Server struct {
	mu    sync.Mutex
	sess  *Session
	webFS fs.FS
}

// NewServer 创建服务器并用 initialSource 初始化活动会话。
func NewServer(webRoot fs.FS, initialSource string) (*Server, error) {
	sess, err := NewSession(initialSource)
	if err != nil {
		return nil, err
	}
	return &Server{sess: sess, webFS: webRoot}, nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeErr(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]string{"error": msg})
}

// Handler 组装路由；静态资源来自内嵌 web FS。
func (srv *Server) Handler() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/state", func(w http.ResponseWriter, r *http.Request) {
		srv.mu.Lock()
		defer srv.mu.Unlock()
		writeJSON(w, 200, map[string]any{"snapshot": srv.sess.Snapshot()})
	})

	mux.HandleFunc("POST /api/actions", func(w http.ResponseWriter, r *http.Request) {
		var a Action
		if err := json.NewDecoder(r.Body).Decode(&a); err != nil {
			writeErr(w, 400, "动作 JSON 解析失败："+err.Error())
			return
		}
		srv.mu.Lock()
		defer srv.mu.Unlock()
		res, err := srv.sess.ApplyAction(a)
		if err != nil {
			writeErr(w, 400, err.Error())
			return
		}
		writeJSON(w, 200, map[string]any{"result": res, "snapshot": srv.sess.Snapshot()})
	})

	mux.HandleFunc("POST /api/replay", func(w http.ResponseWriter, r *http.Request) {
		raw, err := io.ReadAll(r.Body)
		if err != nil {
			writeErr(w, 400, "读取回放日志失败："+err.Error())
			return
		}
		var actions []Action
		trimmed := strings.TrimSpace(string(raw))
		if strings.HasPrefix(trimmed, "[") {
			if err := json.Unmarshal(raw, &actions); err != nil {
				writeErr(w, 400, "动作数组解析失败："+err.Error())
				return
			}
		} else {
			var log ActionLog
			if err := json.Unmarshal(raw, &log); err != nil {
				writeErr(w, 400, "回放日志解析失败："+err.Error())
				return
			}
			actions = log.Actions
		}
		writeJSON(w, 200, Replay(actions))
	})

	mux.HandleFunc("POST /api/function-at", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Source string `json:"source"`
			Line   int    `json:"line"`
			Name   string `json:"name"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			writeErr(w, 400, err.Error())
			return
		}
		var fr *FunctionRange
		var err error
		if req.Name != "" {
			fr, err = ExtractFunction(req.Source, req.Name)
		} else {
			fr, err = LocateFunctionAt(req.Source, req.Line)
		}
		if err != nil {
			writeJSON(w, 200, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		writeJSON(w, 200, map[string]any{"ok": true, "range": fr})
	})

	mux.HandleFunc("GET /api/examples", func(w http.ResponseWriter, r *http.Request) {
		entries, err := fs.ReadDir(srv.webFS, "examples")
		if err != nil {
			writeJSON(w, 200, []any{})
			return
		}
		type exampleInfo struct {
			File        string `json:"file"`
			Name        string `json:"name"`
			Description string `json:"description"`
		}
		var out []exampleInfo
		for _, e := range entries {
			if e.IsDir() || !strings.HasSuffix(e.Name(), ".actions.json") {
				continue
			}
			data, err := fs.ReadFile(srv.webFS, "examples/"+e.Name())
			if err != nil {
				continue
			}
			var log ActionLog
			if json.Unmarshal(data, &log) != nil {
				continue
			}
			out = append(out, exampleInfo{
				File:        "examples/" + e.Name(),
				Name:        log.Name,
				Description: log.Description,
			})
		}
		writeJSON(w, 200, out)
	})

	mux.Handle("GET /", http.FileServerFS(srv.webFS))
	return mux
}
