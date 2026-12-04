// Package server wires the wizard engine to the browser: a small JSON API,
// a Server-Sent Events progress stream, and the embedded single-page UI.
package server

import (
	"encoding/json"
	"fmt"
	"io/fs"
	"net/http"
	"strings"
	"sync"
	"time"

	"intranet-wizard/internal/wizard"
)

// Hub fans engine events out to SSE subscribers.
type Hub struct {
	mu  sync.RWMutex
	sub map[chan wizard.Event]struct{}
}

func NewHub() *Hub { return &Hub{sub: map[chan wizard.Event]struct{}{}} }

func (h *Hub) Subscribe() chan wizard.Event {
	ch := make(chan wizard.Event, 256)
	h.mu.Lock()
	h.sub[ch] = struct{}{}
	h.mu.Unlock()
	return ch
}

func (h *Hub) Unsubscribe(ch chan wizard.Event) {
	h.mu.Lock()
	delete(h.sub, ch)
	h.mu.Unlock()
	close(ch)
}

// Publish is the engine EventSink. Slow subscribers drop individual events
// rather than block the install; the UI also polls /api/journal to reconcile.
func (h *Hub) Publish(ev wizard.Event) {
	h.mu.RLock()
	defer h.mu.RUnlock()
	for ch := range h.sub {
		select {
		case ch <- ev:
		default:
		}
	}
}

// Server holds the engine, event hub and optional static web filesystem.
type Server struct {
	eng   *wizard.Engine
	hub   *Hub
	webFS fs.FS
	mux   *http.ServeMux
}

// New creates the HTTP handler. webFS may be nil (API-only / tests).
func New(eng *wizard.Engine, hub *Hub, webFS fs.FS) *Server {
	s := &Server{eng: eng, hub: hub, webFS: webFS, mux: http.NewServeMux()}
	s.routes()
	return s
}

func (s *Server) Handler() http.Handler { return s.mux }

func (s *Server) routes() {
	s.mux.HandleFunc("/api/state", s.handleState)
	s.mux.HandleFunc("/api/plan", s.handlePlan)
	s.mux.HandleFunc("/api/install", s.handleInstall)
	s.mux.HandleFunc("/api/cancel", s.handleCancel)
	s.mux.HandleFunc("/api/resume", s.handleResume)
	s.mux.HandleFunc("/api/rollback", s.handleRollback)
	s.mux.HandleFunc("/api/reset", s.handleReset)
	s.mux.HandleFunc("/api/seed-demo", s.handleSeedDemo)
	s.mux.HandleFunc("/api/demo-external-edit", s.handleExternalEdit)
	s.mux.HandleFunc("/api/journal", s.handleJournal)
	s.mux.HandleFunc("/api/compare", s.handleCompare)
	s.mux.HandleFunc("/api/tree", s.handleTree)
	s.mux.HandleFunc("/api/events", s.handleEvents)
	s.mux.HandleFunc("/api/health", func(w http.ResponseWriter, _ *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "time": time.Now()})
	})
	if s.webFS != nil {
		sub, err := fs.Sub(s.webFS, "web")
		if err == nil {
			s.mux.Handle("/", http.FileServer(http.FS(sub)))
		}
	}
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

func decodeBody(w http.ResponseWriter, r *http.Request, dst any) bool {
	defer r.Body.Close()
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		writeError(w, http.StatusBadRequest, "请求体不是有效 JSON: "+err.Error())
		return false
	}
	return true
}

type installRequest struct {
	Resume  bool          `json:"resume"`
	Fault   *wizard.Fault `json:"fault"`
	DelayMS int64         `json:"delayMs"`
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeError(w, http.StatusMethodNotAllowed, "use GET")
		return
	}
	j := s.eng.SnapshotJournal()
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"root":    s.eng.Root(),
		"running": s.eng.IsRunning(),
		"summary": s.eng.Summary(),
		"journal": j,
		"categories": map[string]string{
			"new": "新建文件", "overwrite": "覆盖旧文件", "config": "生成配置", "dir": "目录",
		},
	})
}

func (s *Server) handlePlan(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeError(w, http.StatusMethodNotAllowed, "use GET")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "plan": s.eng.PlanView()})
}

func (s *Server) handleInstall(w http.ResponseWriter, r *http.Request) {
	s.startRun(w, r, false)
}

func (s *Server) handleResume(w http.ResponseWriter, r *http.Request) {
	s.startRun(w, r, true)
}

func (s *Server) startRun(w http.ResponseWriter, r *http.Request, resume bool) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	var req installRequest
	if r.Body != nil && r.ContentLength != 0 {
		if !decodeBody(w, r, &req) {
			return
		}
	}
	if req.Resume {
		resume = true
	}
	if s.eng.IsRunning() {
		writeError(w, http.StatusConflict, "已有安装任务正在执行")
		return
	}
	opts := wizard.RunOptions{Resume: resume, Fault: req.Fault, DelayMS: req.DelayMS}
	go func() { _ = s.eng.Run(opts) }()
	writeJSON(w, http.StatusAccepted, map[string]any{"ok": true, "started": true, "resume": resume})
}

func (s *Server) handleCancel(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	s.eng.Cancel()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "cancelRequested": true})
}

func (s *Server) handleRollback(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	if s.eng.IsRunning() {
		writeError(w, http.StatusConflict, "安装仍在执行，请先取消或等待结束")
		return
	}
	go func() { _, _ = s.eng.RollbackNow("manual-restart-recovery") }()
	writeJSON(w, http.StatusAccepted, map[string]any{"ok": true, "rollbackStarted": true})
}

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	plan, err := s.eng.Reset()
	if err != nil {
		writeError(w, http.StatusConflict, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "plan": plan})
}

func (s *Server) handleSeedDemo(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	seeded, plan, err := s.eng.SeedDemo()
	if err != nil {
		writeError(w, http.StatusConflict, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "seeded": seeded, "plan": plan})
}

func (s *Server) handleJournal(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "journal": s.eng.SnapshotJournal()})
}

type externalEditRequest struct {
	Rel     string `json:"rel"`
	Content string `json:"content"`
}

// handleExternalEdit performs a direct, out-of-engine write to simulate a
// different program modifying a target during installation (conflict demo).
func (s *Server) handleExternalEdit(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "use POST")
		return
	}
	var req externalEditRequest
	if r.Body != nil && r.ContentLength != 0 {
		dec := json.NewDecoder(r.Body)
		_ = dec.Decode(&req)
	}
	result, err := s.eng.ExternalDemoEdit(req.Rel, req.Content)
	if err != nil {
		writeError(w, http.StatusConflict, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "edit": result})
}

func (s *Server) handleCompare(w http.ResponseWriter, r *http.Request) {
	rel := r.URL.Query().Get("rel")
	mode := r.URL.Query().Get("mode")
	view, err := s.eng.Compare(rel, mode)
	if err != nil {
		writeError(w, http.StatusNotFound, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "compare": view})
}

func (s *Server) handleTree(w http.ResponseWriter, r *http.Request) {
	nodes, err := s.eng.Tree()
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "tree": nodes})
}

// handleEvents streams engine events as SSE. On connect it sends the current
// journal snapshot so a freshly opened page immediately reflects recovery
// state after a server restart.
func (s *Server) handleEvents(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeError(w, http.StatusMethodNotAllowed, "use GET")
		return
	}
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "streaming not supported")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")

	ch := s.hub.Subscribe()
	defer s.hub.Unsubscribe(ch)

	send := func(ev wizard.Event) {
		b, err := json.Marshal(ev)
		if err != nil {
			return
		}
		fmt.Fprintf(w, "data: %s\n\n", b)
		flusher.Flush()
	}

	// Snapshot first.
	send(wizard.Event{Type: "snapshot", Time: time.Now(), Journal: s.eng.SnapshotJournal()})

	heartbeat := time.NewTicker(15 * time.Second)
	defer heartbeat.Stop()
	ctx := r.Context()
	for {
		select {
		case <-ctx.Done():
			return
		case ev, ok := <-ch:
			if !ok {
				return
			}
			send(ev)
		case <-heartbeat.C:
			fmt.Fprint(w, ": heartbeat\n\n")
			flusher.Flush()
		}
	}
}

// CORS is not needed (same origin), but a small security header set keeps the
// API honest about the local-only nature.
func SecurityHeaders(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Referrer-Policy", "no-referrer")
		if strings.HasPrefix(r.URL.Path, "/api/") {
			w.Header().Set("Cache-Control", "no-store")
		}
		next.ServeHTTP(w, r)
	})
}
