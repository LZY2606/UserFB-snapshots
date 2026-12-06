package wiz

import (
	"encoding/json"
	"fmt"
	"io/fs"
	"net/http"
	"os"
	"strings"
)

// Hub fans engine events out to Server-Sent Events clients.
type Hub struct {
	chans map[chan string]struct{}
}

// NewHub creates an empty event hub.
func NewHub() *Hub { return &Hub{chans: map[chan string]struct{}{}} }

// Subscribe registers a buffered client channel.
func (h *Hub) Subscribe() chan string {
	ch := make(chan string, 128)
	h.chans[ch] = struct{}{}
	return ch
}

// Unsubscribe removes a client.
func (h *Hub) Unsubscribe(ch chan string) {
	delete(h.chans, ch)
	close(ch)
}

// Broadcast sends a JSON envelope to all clients; slow clients are dropped.
func (h *Hub) Broadcast(envelope string) {
	for ch := range h.chans {
		select {
		case ch <- envelope:
		default:
			// Drop for a stalled SSE client; the browser also polls /api/state.
		}
	}
}

// Server is the browser-facing HTTP application. All file work is performed by
// Engine; handlers only translate JSON.
type Server struct {
	Eng *Engine
	Hub *Hub
	mux *http.ServeMux
}

// NewServer wires routes and serves the embedded web UI from webFS (root of the
// embedded subtree containing index.html, app.js, styles.css).
func NewServer(eng *Engine, webFS fs.FS) *Server {
	s := &Server{Eng: eng, Hub: NewHub(), mux: http.NewServeMux()}
	eng.OnEvent = func(ev Event) {
		raw, _ := json.Marshal(map[string]any{"type": "event", "event": ev})
		s.Hub.Broadcast(string(raw))
		state := eng.State()
		sr, _ := json.Marshal(map[string]any{"type": "state", "state": state})
		s.Hub.Broadcast(string(sr))
	}

	s.mux.HandleFunc("GET /api/health", s.handleHealth)
	s.mux.HandleFunc("GET /api/state", s.handleState)
	s.mux.HandleFunc("GET /api/events", s.handleEvents)
	s.mux.HandleFunc("GET /api/package", s.handlePackage)
	s.mux.HandleFunc("GET /api/preview-scenario", s.handlePreviewScenario)
	s.mux.HandleFunc("GET /api/journal", s.handleJournal)
	s.mux.HandleFunc("GET /api/compare", s.handleCompare)
	s.mux.HandleFunc("POST /api/runs", s.handleStart)
	s.mux.HandleFunc("POST /api/cancel", s.handleCancel)
	s.mux.HandleFunc("POST /api/resume", s.handleResume)
	s.mux.HandleFunc("POST /api/restart-engine", s.handleRestart)
	s.mux.HandleFunc("POST /api/reset", s.handleReset)
	s.mux.HandleFunc("POST /api/debug/external-modify", s.handleExternalModify)

	if webFS != nil {
		s.mux.Handle("GET /", http.FileServer(http.FS(webFS)))
	}
	return s
}

// Handler returns the root http.Handler.
func (s *Server) Handler() http.Handler { return s.mux }

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func writeErr(w http.ResponseWriter, code int, err error) {
	writeJSON(w, code, map[string]any{"ok": false, "error": err.Error()})
}

func decodeBody(w http.ResponseWriter, r *http.Request, dst any) bool {
	defer r.Body.Close()
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(dst); err != nil {
		writeErr(w, http.StatusBadRequest, fmt.Errorf("请求体不是合法 JSON: %w", err))
		return false
	}
	return true
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, 200, map[string]any{"ok": true, "pid": os.Getpid(), "root": s.Eng.L.Root})
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, 200, map[string]any{"ok": true, "state": s.Eng.State()})
}

func (s *Server) handleEvents(w http.ResponseWriter, r *http.Request) {
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeErr(w, http.StatusInternalServerError, fmt.Errorf("流式响应不被支持"))
		return
	}
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	ch := s.Hub.Subscribe()
	defer s.Hub.Unsubscribe(ch)

	// Initial snapshot so a freshly connected UI renders immediately.
	initial, _ := json.Marshal(map[string]any{"type": "state", "state": s.Eng.State()})
	fmt.Fprintf(w, "data: %s\n\n", initial)
	flusher.Flush()

	ctx := r.Context()
	for {
		select {
		case <-ctx.Done():
			return
		case msg, ok := <-ch:
			if !ok {
				return
			}
			fmt.Fprintf(w, "data: %s\n\n", msg)
			flusher.Flush()
		}
	}
}

func (s *Server) handlePackage(w http.ResponseWriter, r *http.Request) {
	pkg, plan, disk, err := s.Eng.PackagePreview()
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "package": pkg, "plan": plan, "disk": disk})
}

func (s *Server) handlePreviewScenario(w http.ResponseWriter, r *http.Request) {
	name := r.URL.Query().Get("scenario")
	plan, disk, err := s.Eng.ScenarioPreview(name)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "plan": plan, "disk": disk})
}

func (s *Server) handleJournal(w http.ResponseWriter, r *http.Request) {
	limit := 200
	events, err := s.Eng.JournalTail(limit)
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "events": events})
}

func (s *Server) handleCompare(w http.ResponseWriter, r *http.Request) {
	q := r.URL.Query()
	view, err := s.Eng.Compare(q.Get("runId"), q.Get("stepId"))
	if err != nil {
		writeErr(w, http.StatusNotFound, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "compare": view})
}

func (s *Server) handleStart(w http.ResponseWriter, r *http.Request) {
	var req StartRequest
	if !decodeBody(w, r, &req) {
		return
	}
	run, err := s.Eng.StartRun(req)
	if err != nil {
		writeErr(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, 202, map[string]any{"ok": true, "run": run})
}

func (s *Server) handleCancel(w http.ResponseWriter, r *http.Request) {
	if err := s.Eng.Cancel(); err != nil {
		writeErr(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "state": s.Eng.State()})
}

func (s *Server) handleResume(w http.ResponseWriter, r *http.Request) {
	var req ResumeRequest
	if r.Body != nil {
		_ = json.NewDecoder(r.Body).Decode(&req)
	}
	run, err := s.Eng.Resume(req)
	if err != nil {
		writeErr(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "run": run})
}

func (s *Server) handleRestart(w http.ResponseWriter, r *http.Request) {
	st, err := s.Eng.RestartEngine()
	if err != nil {
		writeErr(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "state": st})
}

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	var req ResetRequest
	if r.Body != nil {
		_ = json.NewDecoder(r.Body).Decode(&req)
	}
	if strings.TrimSpace(req.Seed) == "" {
		req.Seed = "package"
	}
	st, err := s.Eng.Reset(req.Seed)
	if err != nil {
		writeErr(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "state": st})
}

func (s *Server) handleExternalModify(w http.ResponseWriter, r *http.Request) {
	var req ExternalModifyRequest
	if !decodeBody(w, r, &req) {
		return
	}
	out, err := s.Eng.ExternalModify(req)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "result": out, "state": s.Eng.State()})
}
