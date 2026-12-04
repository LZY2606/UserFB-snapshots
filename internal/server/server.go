// Package server exposes the core library over a small JSON HTTP API and
// serves the native-browser single-page editor. It uses only the standard
// library.
package server

import (
	"embed"
	"encoding/json"
	"io/fs"
	"net/http"
	"strings"

	"boolmod/internal/core"
	"boolmod/internal/model"
	"boolmod/internal/validate"
)

//go:embed webassets
var webAssets embed.FS

// Server wraps a module store and its HTTP routes.
type Server struct {
	Store *core.Store
}

// New builds a server backed by an already seeded store.
func New(store *core.Store) *Server { return &Server{Store: store} }

// Handler wires every route.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/library", s.handleLibrary)
	mux.HandleFunc("GET /api/version", s.handleVersion)
	mux.HandleFunc("POST /api/commit", s.handleCommit)
	mux.HandleFunc("POST /api/rebind", s.handleRebind)
	mux.HandleFunc("POST /api/compare", s.handleCompare)
	mux.HandleFunc("POST /api/eval", s.handleEval)
	mux.HandleFunc("POST /api/reset", s.handleReset)
	sub, err := fs.Sub(webAssets, "webassets")
	if err != nil {
		panic(err)
	}
	mux.Handle("GET /", http.FileServer(http.FS(sub)))
	return mux
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func writeOK(w http.ResponseWriter, data any) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "data": data})
}

func writeErr(w http.ResponseWriter, err error) {
	if ve, ok := err.(*validate.Error); ok {
		writeJSON(w, http.StatusUnprocessableEntity, map[string]any{"ok": false, "error": ve})
		return
	}
	writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": map[string]string{"message": err.Error()}})
}

func (s *Server) handleLibrary(w http.ResponseWriter, r *http.Request) {
	writeOK(w, map[string]any{"modules": s.Store.List(), "versions": s.Store.Snapshot()})
}

func (s *Server) handleVersion(w http.ResponseWriter, r *http.Request) {
	v, ok := s.Store.Get(r.URL.Query().Get("full"))
	if !ok {
		writeErr(w, &validate.Error{Problems: []validate.Problem{{Code: "version.missing", Message: "版本不存在"}}})
		return
	}
	writeOK(w, v)
}

type commitReq struct {
	Version model.Version `json:"version"`
}

func (s *Server) handleCommit(w http.ResponseWriter, r *http.Request) {
	var req commitReq
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, err)
		return
	}
	v, err := s.Store.Commit(req.Version)
	if err != nil {
		writeErr(w, err)
		return
	}
	writeOK(w, v)
}

type rebindReq struct {
	ModuleID string              `json:"moduleId"`
	Version  int                 `json:"version"`
	Changes  []core.RebindChange `json:"changes"`
}

func (s *Server) handleRebind(w http.ResponseWriter, r *http.Request) {
	var req rebindReq
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, err)
		return
	}
	v, err := s.Store.Rebind(req.ModuleID, req.Version, req.Changes)
	if err != nil {
		writeErr(w, err)
		return
	}
	writeOK(w, v)
}

type compareReq struct {
	Old string `json:"old"`
	New string `json:"new"`
}

func (s *Server) handleCompare(w http.ResponseWriter, r *http.Request) {
	var req compareReq
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, err)
		return
	}
	rep, err := s.Store.Compare(req.Old, req.New)
	if err != nil {
		writeErr(w, err)
		return
	}
	writeOK(w, rep)
}

type evalReq struct {
	Full  string          `json:"full"`
	Input map[string]bool `json:"input"`
}

func (s *Server) handleEval(w http.ResponseWriter, r *http.Request) {
	var req evalReq
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, err)
		return
	}
	out, frames, err := s.Store.Eval(req.Full, req.Input)
	if err != nil {
		writeErr(w, err)
		return
	}
	writeOK(w, map[string]any{"outputs": out, "frames": frames})
}

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	fresh := core.NewStore()
	if err := core.SeedInto(fresh); err != nil {
		writeErr(w, err)
		return
	}
	vs, next := fresh.Internals()
	s.Store.Reset(vs, next)
	writeOK(w, map[string]any{"modules": s.Store.List()})
}

// Dispatch executes one API request against a store without HTTP. The CLI
// test harness and the HTTP handlers share this exact code path.
func Dispatch(store *core.Store, req map[string]any) (any, error) {
	op, _ := req["op"].(string)
	raw, err := json.Marshal(req)
	if err != nil {
		return nil, err
	}
	switch op {
	case "library":
		return map[string]any{"modules": store.List(), "versions": store.Snapshot()}, nil
	case "reset":
		fresh := core.NewStore()
		if err := core.SeedInto(fresh); err != nil {
			return nil, err
		}
		vs, next := fresh.Internals()
		store.Reset(vs, next)
		return map[string]any{"modules": store.List()}, nil
	case "commit":
		var cr commitReq
		if err := json.Unmarshal(raw, &cr); err != nil {
			return nil, err
		}
		return store.Commit(cr.Version)
	case "rebind":
		var rr rebindReq
		if err := json.Unmarshal(raw, &rr); err != nil {
			return nil, err
		}
		return store.Rebind(rr.ModuleID, rr.Version, rr.Changes)
	case "compare":
		var cr compareReq
		if err := json.Unmarshal(raw, &cr); err != nil {
			return nil, err
		}
		return store.Compare(cr.Old, cr.New)
	case "eval":
		var er evalReq
		if err := json.Unmarshal(raw, &er); err != nil {
			return nil, err
		}
		out, frames, err := store.Eval(er.Full, er.Input)
		if err != nil {
			return nil, err
		}
		return map[string]any{"outputs": out, "frames": frames}, nil
	}
	return nil, &validate.Error{Problems: []validate.Problem{{Code: "op.unknown", Message: "未知操作: " + strings.TrimSpace(op)}}}
}
