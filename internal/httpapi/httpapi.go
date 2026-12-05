// Package httpapi exposes the drag-session protocol and the static UI.
package httpapi

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"net/http"
	"path"
	"strings"
	"time"

	"crosswindowdrop/internal/app"
	"crosswindowdrop/web"
)

// Server wraps the session store with HTTP handlers.
type Server struct {
	Store *app.Server
	Mux   *http.ServeMux
}

// New builds the HTTP surface. maxWait caps a single wait request so a
// dropped target connection cannot park a handler forever; the UI polls and
// cancellation still releases immediately through the store.
func New(store *app.Server) *Server {
	s := &Server{Store: store, Mux: http.NewServeMux()}
	s.Mux.HandleFunc("GET /api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	})
	s.Mux.HandleFunc("POST /api/reset", func(w http.ResponseWriter, r *http.Request) {
		store.Reset()
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	})
	s.Mux.HandleFunc("GET /api/sessions", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"sessions": store.List()})
	})
	s.Mux.HandleFunc("POST /api/sessions", s.handleBegin)
	s.Mux.HandleFunc("GET /api/sessions/{id}", s.handleGet)
	s.Mux.HandleFunc("POST /api/sessions/{id}/hold", s.handleHold)
	s.Mux.HandleFunc("POST /api/sessions/{id}/release", s.handleRelease)
	s.Mux.HandleFunc("POST /api/sessions/{id}/accept", s.handleAccept)
	s.Mux.HandleFunc("POST /api/sessions/{id}/cancel", s.handleCancel)
	s.Mux.HandleFunc("POST /api/sessions/{id}/close-source", s.handleCloseSource)
	s.Mux.HandleFunc("POST /api/sessions/{id}/complete", s.handleComplete)
	s.Mux.HandleFunc("POST /api/sessions/{id}/wait", s.handleWait)
	s.Mux.HandleFunc("POST /api/source/{source}/close", s.handleCloseSourceWindow)
	s.Mux.HandleFunc("GET /api/target/{id}", s.handleGetTarget)
	s.Mux.HandleFunc("POST /api/target/{id}/support", s.handleSupportTarget)
	s.Mux.HandleFunc("POST /api/target/{id}/rotate", s.handleRotateTarget)
	s.Mux.HandleFunc("POST /api/target/{id}/close", s.handleCloseTarget)

	s.Mux.HandleFunc("/", s.serveStatic)
	return s
}

func (s *Server) serveStatic(w http.ResponseWriter, r *http.Request) {
	p := strings.TrimPrefix(path.Clean(r.URL.Path), "/")
	if p == "" || p == "." {
		p = "index.html"
	}
	ext := path.Ext(p)
	if ext != ".html" && ext != ".js" && ext != ".css" {
		http.NotFound(w, r)
		return
	}
	data, err := web.FS.ReadFile(p)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	if ct := mime.TypeByExtension(ext); ct != "" {
		w.Header().Set("Content-Type", ct)
	}
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

func (s *Server) handleGetTarget(w http.ResponseWriter, r *http.Request) {
	t, err := s.Store.GetTarget(r.PathValue("id"))
	if err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"target": t})
}

func (s *Server) handleSupportTarget(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Supports []string `json:"supports"`
	}
	if err := decode(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	t, err := s.Store.GetTarget(r.PathValue("id"))
	if err != nil {
		t = app.Target{ID: r.PathValue("id"), Placement: r.PathValue("id") + "-drop-0"}
	}
	t.Supports = body.Supports
	s.Store.SetTarget(t)
	t, _ = s.Store.GetTarget(r.PathValue("id"))
	writeJSON(w, http.StatusOK, map[string]any{"target": t})
}

func (s *Server) handleRotateTarget(w http.ResponseWriter, r *http.Request) {
	t, err := s.Store.RotateTarget(r.PathValue("id"))
	if err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"target": t})
}

func (s *Server) handleCloseTarget(w http.ResponseWriter, r *http.Request) {
	terminated := s.Store.CloseTarget(r.PathValue("id"))
	writeJSON(w, http.StatusOK, map[string]any{"sessions": terminated})
}

func (s *Server) handleBegin(w http.ResponseWriter, r *http.Request) {
	var m app.Metadata
	if err := decode(r, &m); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	if m.Source == "" {
		m.Source = "source"
	}
	sn, err := s.Store.Begin(m)
	if err != nil {
		writeError(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"session": sn})
}

func (s *Server) handleGet(w http.ResponseWriter, r *http.Request) {
	sn, err := s.Store.Get(r.PathValue("id"))
	if err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"session": sn})
}

func (s *Server) handleHold(w http.ResponseWriter, r *http.Request) {
	if err := s.Store.HoldGate(r.PathValue("id")); err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	writeOK(w)
}

func (s *Server) handleRelease(w http.ResponseWriter, r *http.Request) {
	if err := s.Store.ReleaseGate(r.PathValue("id")); err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	writeOK(w)
}

func (s *Server) handleAccept(w http.ResponseWriter, r *http.Request) {
	var req app.ImportRequest
	if err := decode(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	id := r.PathValue("id")
	format, err := s.Store.Accept(id, req)
	if err != nil {
		status := http.StatusConflict
		if errors.Is(err, app.ErrUnknownSession) {
			status = http.StatusNotFound
		}
		writeError(w, status, err)
		return
	}
	sn, _ := s.Store.Get(id)
	writeJSON(w, http.StatusOK, map[string]any{"format": format, "session": sn})
}

func (s *Server) handleCancel(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Reason     string `json:"reason"`
		TargetGone bool   `json:"targetGone"`
	}
	if err := decode(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	if body.Reason == "" {
		body.Reason = "drag-abort"
	}
	id := r.PathValue("id")
	if err := s.Store.Cancel(id, body.Reason, body.TargetGone); err != nil {
		status := http.StatusConflict
		if errors.Is(err, app.ErrUnknownSession) {
			status = http.StatusNotFound
		}
		writeError(w, status, err)
		return
	}
	sn, _ := s.Store.Get(id)
	writeJSON(w, http.StatusOK, map[string]any{"session": sn})
}

func (s *Server) handleCloseSource(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	if err := s.Store.CloseSource(id); err != nil {
		writeError(w, http.StatusNotFound, err)
		return
	}
	sn, _ := s.Store.Get(id)
	writeJSON(w, http.StatusOK, map[string]any{"session": sn})
}

func (s *Server) handleCloseSourceWindow(w http.ResponseWriter, r *http.Request) {
	source := r.PathValue("source")
	affected := []app.Snapshot{}
	for _, sn := range s.Store.List() {
		if sn.Metadata.Source != source {
			continue
		}
		switch sn.State {
		case app.StateAdvertising, app.StateGenerating, app.StateReady:
			if err := s.Store.CloseSource(sn.ID); err != nil {
				writeError(w, http.StatusInternalServerError, err)
				return
			}
			if after, err := s.Store.Get(sn.ID); err == nil {
				affected = append(affected, after)
			}
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"sessions": affected})
}

func (s *Server) handleComplete(w http.ResponseWriter, r *http.Request) {
	var req app.ImportRequest
	if err := decode(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	id := r.PathValue("id")
	content, err := s.Store.Complete(id, req)
	if err != nil {
		status := http.StatusConflict
		if errors.Is(err, app.ErrUnknownSession) {
			status = http.StatusNotFound
		}
		writeError(w, status, err)
		return
	}
	sn, _ := s.Store.Get(id)
	writeJSON(w, http.StatusOK, map[string]any{
		"session": sn,
		"content": content,
		"format":  sn.Format,
		"bytes":   len(content),
	})
}

func (s *Server) handleWait(w http.ResponseWriter, r *http.Request) {
	var body struct {
		TimeoutMs int `json:"timeoutMs"`
	}
	_ = decode(r, &body)
	if body.TimeoutMs <= 0 || body.TimeoutMs > 10000 {
		body.TimeoutMs = 5000
	}
	id := r.PathValue("id")
	start := time.Now()
	sn, err := s.Store.WaitForGenerated(id, time.Duration(body.TimeoutMs)*time.Millisecond)
	if err != nil && errors.Is(err, app.ErrUnknownSession) {
		writeError(w, http.StatusNotFound, err)
		return
	}
	// A long-poll timeout is not an error: it simply says "still generating".
	writeJSON(w, http.StatusOK, map[string]any{
		"session":  sn,
		"released": true,
		"waitedMs": time.Since(start).Milliseconds(),
		"timedOut": err != nil,
		"message":  errString(err),
	})
}

func decode(r *http.Request, v any) error {
	defer r.Body.Close()
	body, err := io.ReadAll(io.LimitReader(r.Body, 1<<20))
	if err != nil {
		return err
	}
	if len(body) == 0 {
		return nil
	}
	if err := json.Unmarshal(body, v); err != nil {
		return fmt.Errorf("invalid JSON: %w", err)
	}
	return nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeOK(w http.ResponseWriter) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func writeError(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]any{"error": err.Error()})
}

func errString(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}
