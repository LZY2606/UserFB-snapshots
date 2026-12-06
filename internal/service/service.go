// Package service wires layout validation, simulation and persistence into an
// HTTP JSON API used by the browser editor. Everything runs locally.
package service

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"strings"

	"layoutlab/internal/demos"
	"layoutlab/internal/layout"
	"layoutlab/internal/store"
)

// Server serves the editor, demos and the local layout API.
type Server struct {
	Store    *store.Store
	WebDir   string
	MaxBytes int64
}

// New returns a server rooted at the given store and static web directory.
func New(st *store.Store, webDir string) *Server {
	return &Server{Store: st, WebDir: webDir, MaxBytes: 4 << 20}
}

// Routes returns the HTTP handler with JSON endpoints under /api/.
func (s *Server) Routes() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("/api/health", s.handleHealth)
	mux.HandleFunc("/api/demos", s.handleDemos)
	mux.HandleFunc("/api/demos/", s.handleDemo)
	mux.HandleFunc("/api/validate", s.handleValidate)
	mux.HandleFunc("/api/simulate", s.handleSimulate)
	mux.HandleFunc("/api/preview", s.handlePreview)
	mux.HandleFunc("/api/layouts", s.handleLayouts)
	mux.HandleFunc("/api/layouts/", s.handleLayout)

	mux.Handle("/", http.FileServer(http.Dir(s.WebDir)))
	return loggingMiddleware(mux)
}

func loggingMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		next.ServeHTTP(w, r)
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

type apiError struct {
	Error   string `json:"error"`
	Details any    `json:"details,omitempty"`
}

func fail(w http.ResponseWriter, status int, format string, args ...any) {
	writeJSON(w, status, apiError{Error: fmt.Sprintf(format, args...)})
}

func (s *Server) decode(w http.ResponseWriter, r *http.Request, dst any) bool {
	if r.Method != http.MethodPost {
		fail(w, http.StatusMethodNotAllowed, "method not allowed")
		return false
	}
	r.Body = http.MaxBytesReader(w, r.Body, s.MaxBytes)
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		fail(w, http.StatusBadRequest, "invalid JSON body: %v", err)
		return false
	}
	if err := dec.Decode(&struct{}{}); err != io.EOF {
		fail(w, http.StatusBadRequest, "JSON body must contain a single value")
		return false
	}
	return true
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "layoutlab"})
}

func (s *Server) handleDemos(w http.ResponseWriter, r *http.Request) {
	out := []map[string]any{}
	for _, l := range demos.Ordered() {
		out = append(out, map[string]any{"id": l.ID, "name": l.Name})
	}
	writeJSON(w, http.StatusOK, map[string]any{"demos": out})
}

func (s *Server) handleDemo(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimPrefix(r.URL.Path, "/api/demos/")
	l, ok := demos.Lookup(id)
	if !ok {
		fail(w, http.StatusNotFound, "unknown demo %q", id)
		return
	}
	v := layout.Validate(l)
	writeJSON(w, http.StatusOK, map[string]any{
		"layout":     l,
		"validation": v,
	})
}

type validateRequest struct {
	Layout *layout.Layout `json:"layout"`
}

func (s *Server) handleValidate(w http.ResponseWriter, r *http.Request) {
	var req validateRequest
	if !s.decode(w, r, &req) {
		return
	}
	if req.Layout == nil {
		fail(w, http.StatusBadRequest, "layout is required")
		return
	}
	v := layout.Validate(req.Layout)
	status := http.StatusOK
	if !v.OK {
		status = http.StatusUnprocessableEntity
	}
	writeJSON(w, status, v)
}

type simulateRequest struct {
	Layout  *layout.Layout  `json:"layout"`
	Session *layout.Session `json:"session,omitempty"`
	Ops     []layout.Op     `json:"ops"`
}

func (s *Server) handleSimulate(w http.ResponseWriter, r *http.Request) {
	var req simulateRequest
	if !s.decode(w, r, &req) {
		return
	}
	if req.Layout == nil || req.Ops == nil {
		fail(w, http.StatusBadRequest, "layout and ops are required")
		return
	}
	sess := layout.NewSession()
	if req.Session != nil {
		sess = *req.Session
	}
	final, steps, err := layout.RunOps(req.Layout, sess, req.Ops)
	if err != nil {
		fail(w, http.StatusBadRequest, "%v", err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"final":   final,
		"steps":   steps,
		"preview": layout.BuildPreview(req.Layout, final),
	})
}

type previewRequest struct {
	Layout  *layout.Layout  `json:"layout"`
	Session *layout.Session `json:"session"`
	Op      *layout.Op      `json:"op,omitempty"`
}

// handlePreview applies one op (if given) and returns the resulting session,
// the observable step and the pending-prefix preview. The editor calls this on
// every key press.
func (s *Server) handlePreview(w http.ResponseWriter, r *http.Request) {
	var req previewRequest
	if !s.decode(w, r, &req) {
		return
	}
	if req.Layout == nil {
		fail(w, http.StatusBadRequest, "layout is required")
		return
	}
	sess := layout.NewSession()
	if req.Session != nil {
		sess = *req.Session
	}
	var step *layout.Step
	if req.Op != nil {
		next, st, err := layout.Apply(req.Layout, sess, *req.Op)
		if err != nil {
			fail(w, http.StatusBadRequest, "%v", err)
			return
		}
		sess, step = next, &st
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"session": sess,
		"step":    step,
		"preview": layout.BuildPreview(req.Layout, sess),
	})
}

type saveRequest struct {
	Layout *layout.Layout `json:"layout"`
}

func (s *Server) handleLayouts(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		ids, err := s.Store.List()
		if err != nil {
			fail(w, http.StatusInternalServerError, "list layouts: %v", err)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"layouts": ids})
	case http.MethodPost:
		var req saveRequest
		if !s.decode(w, r, &req) {
			return
		}
		if req.Layout == nil {
			fail(w, http.StatusBadRequest, "layout is required")
			return
		}
		v, err := s.Store.Save(req.Layout)
		if errors.Is(err, store.ErrInvalidID) {
			writeJSON(w, http.StatusUnprocessableEntity, map[string]any{
				"ok": false, "error": err.Error(), "validation": v,
			})
			return
		}
		if err != nil {
			fail(w, http.StatusInternalServerError, "save layout: %v", err)
			return
		}
		if !v.OK {
			writeJSON(w, http.StatusUnprocessableEntity, map[string]any{
				"ok": false, "error": "布局校验失败，拒绝保存", "validation": v,
			})
			return
		}
		writeJSON(w, http.StatusCreated, map[string]any{"ok": true, "id": req.Layout.ID, "validation": v})
	default:
		fail(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}

func (s *Server) handleLayout(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimPrefix(r.URL.Path, "/api/layouts/")
	if id == "" {
		fail(w, http.StatusNotFound, "missing layout id")
		return
	}
	switch r.Method {
	case http.MethodGet:
		l, err := s.Store.Load(id)
		if err != nil {
			if os.IsNotExist(err) {
				fail(w, http.StatusNotFound, "layout %q not found", id)
				return
			}
			fail(w, http.StatusInternalServerError, "load layout: %v", err)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"layout":     l,
			"validation": layout.Validate(l),
			"stateIds":   layout.StateIdentities(l),
		})
	case http.MethodDelete:
		if err := s.Store.Delete(id); err != nil {
			if os.IsNotExist(err) {
				fail(w, http.StatusNotFound, "layout %q not found", id)
				return
			}
			fail(w, http.StatusInternalServerError, "delete layout: %v", err)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	default:
		fail(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}
