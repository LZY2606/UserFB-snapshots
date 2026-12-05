// Package server exposes the simulated device over plain HTTP for the native
// browser UI. It serves only local, packaged JSON state; no external service or
// account is involved.
package server

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"strconv"

	"otpwriter/internal/hw"
)

// Server wires the controller to HTTP handlers.
type Server struct {
	ctl     *hw.Controller
	webRoot string
	mux     *http.ServeMux
}

// New creates a server serving static files from webRoot.
func New(ctl *hw.Controller, webRoot string) *Server {
	s := &Server{ctl: ctl, webRoot: webRoot, mux: http.NewServeMux()}
	s.mux.HandleFunc("GET /api/state", s.handleState)
	s.mux.HandleFunc("POST /api/plan", s.handlePlan)
	s.mux.HandleFunc("POST /api/confirm", s.handleConfirm)
	s.mux.HandleFunc("POST /api/step", s.handleStep)
	s.mux.HandleFunc("POST /api/fault", s.handleFault)
	s.mux.HandleFunc("POST /api/recover", s.handleRecover)
	s.mux.HandleFunc("POST /api/abort", s.handleAbort)
	s.mux.Handle("GET /", http.FileServer(http.Dir(webRoot)))
	return s
}

// ServeHTTP routes requests and applies no-store caching so the browser always
// sees the current JSON files.
func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	s.mux.ServeHTTP(w, r)
}

type apiError struct {
	Error string `json:"error"`
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetIndent("", "  ")
	_ = enc.Encode(v)
}

func (s *Server) fail(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, apiError{Error: err.Error()})
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	state, err := s.ctl.State()
	if err != nil {
		s.fail(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, state)
}

func (s *Server) handlePlan(w http.ResponseWriter, r *http.Request) {
	var req hw.RequestFromTarget
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		s.fail(w, http.StatusBadRequest, fmt.Errorf("invalid request: %w", err))
		return
	}
	res, err := s.ctl.BuildPlanAndRemember(req.ToPlanRequest())
	if err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleConfirm(w http.ResponseWriter, r *http.Request) {
	var body struct {
		PlanID string `json:"planId"`
		Digest string `json:"digest"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		s.fail(w, http.StatusBadRequest, fmt.Errorf("invalid request: %w", err))
		return
	}
	sess, err := s.ctl.Confirm(body.PlanID, body.Digest)
	if err != nil {
		s.fail(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusOK, sess)
}

func (s *Server) handleStep(w http.ResponseWriter, r *http.Request) {
	sess, err := s.ctl.Step()
	if err != nil {
		s.fail(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusOK, sess)
}

func (s *Server) handleFault(w http.ResponseWriter, r *http.Request) {
	var body struct {
		StepIndex int    `json:"stepIndex"`
		Mode      string `json:"mode"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		s.fail(w, http.StatusBadRequest, fmt.Errorf("invalid request: %w", err))
		return
	}
	if err := s.ctl.ArmFault(body.StepIndex, body.Mode); err != nil {
		s.fail(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "armed": body})
}

func (s *Server) handleRecover(w http.ResponseWriter, r *http.Request) {
	var req hw.RequestFromTarget
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		s.fail(w, http.StatusBadRequest, fmt.Errorf("invalid request: %w", err))
		return
	}
	res, old, err := s.ctl.Recover(req.ToPlanRequest())
	if err != nil {
		s.fail(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"plan": res, "previousSession": old, "writeActions": 0})
}

func (s *Server) handleAbort(w http.ResponseWriter, r *http.Request) {
	if err := s.ctl.Abort(); err != nil {
		s.fail(w, http.StatusConflict, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

// Addr is a tiny helper for cmd/server.
func Addr(port int) string { return "127.0.0.1:" + strconv.Itoa(port) }

// ResolveWebRoot finds the web directory relative to the executable or cwd.
func ResolveWebRoot() (string, error) {
	candidates := []string{"web", filepath.Join("..", "web")}
	if exe, err := os.Executable(); err == nil {
		candidates = append(candidates, filepath.Join(filepath.Dir(exe), "web"))
	}
	for _, c := range candidates {
		if info, err := os.Stat(filepath.Join(c, "index.html")); err == nil && !info.IsDir() {
			abs, _ := filepath.Abs(c)
			return abs, nil
		}
	}
	return "", errors.New("找不到 web/index.html")
}
