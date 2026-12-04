// Package server exposes the Go checker over HTTP and serves the native
// browser editor from the embedded web assets.
package server

import (
	"encoding/json"
	"errors"
	"io/fs"
	"log"
	"net/http"
	"strings"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
	"borrowcheck/internal/replay"
	webassets "borrowcheck/web"
)

// Server bundles the HTTP routes.
type Server struct {
	mux *http.ServeMux
}

// New constructs the server with all routes registered.
func New() *Server {
	s := &Server{mux: http.NewServeMux()}
	s.routes()
	return s
}

// Handler returns the root http.Handler (CORS + logging wrapped).
func (s *Server) Handler() http.Handler {
	return withCORS(recoverer(s.mux))
}

func (s *Server) routes() {
	s.mux.HandleFunc("GET /api/health", s.handleHealth)
	s.mux.HandleFunc("POST /api/analyze", s.handleAnalyze)
	s.mux.HandleFunc("POST /api/trace", s.handleTrace)
	s.mux.HandleFunc("POST /api/replay", s.handleReplay)

	// Static native browser page and modules from the embedded FS.
	sub, err := fs.Sub(webassets.FS, ".")
	if err != nil {
		log.Fatalf("web assets: %v", err)
	}
	fileServer := http.FileServer(http.FS(sub))
	s.mux.Handle("GET /", contentTypeGuard(fileServer))
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"service": "borrowcheck",
		"version": "1.0.0",
		"engine":  "go-embedded-analyzer",
	})
}

type analyzeRequest struct {
	Doc *lang.Doc `json:"doc"`
}

func (s *Server) handleAnalyze(w http.ResponseWriter, r *http.Request) {
	req, err := decodeRequest[analyzeRequest](w, r)
	if err != nil {
		return
	}
	if req.Doc == nil {
		writeError(w, http.StatusBadRequest, "BAD_REQUEST", "请求缺少 doc 字段")
		return
	}
	res, err := analyze.Run(req.Doc)
	if err != nil {
		writeDocError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

type traceRequest struct {
	Doc        *lang.Doc      `json:"doc"`
	Assignment map[string]bool `json:"assignment"`
}

func (s *Server) handleTrace(w http.ResponseWriter, r *http.Request) {
	req, err := decodeRequest[traceRequest](w, r)
	if err != nil {
		return
	}
	if req.Doc == nil {
		writeError(w, http.StatusBadRequest, "BAD_REQUEST", "请求缺少 doc 字段")
		return
	}
	res, err := analyze.RunTrace(req.Doc, req.Assignment)
	if err != nil {
		writeDocError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

type replayRequest struct {
	Doc        *lang.Doc             `json:"doc"`
	Assignment map[string]bool        `json:"assignment"`
	Witness    *replay.WitnessInput  `json:"witness"`
	LocPath    string                `json:"locPath"`
	Code       string                `json:"code"`
}

func (s *Server) handleReplay(w http.ResponseWriter, r *http.Request) {
	req, err := decodeRequest[replayRequest](w, r)
	if err != nil {
		return
	}
	if req.Doc == nil {
		writeError(w, http.StatusBadRequest, "BAD_REQUEST", "请求缺少 doc 字段")
		return
	}
	wit := req.Witness
	if wit == nil {
		wit = &replay.WitnessInput{Assignment: req.Assignment, LocPath: req.LocPath, Code: req.Code}
	}
	if req.LocPath != "" {
		wit.LocPath = req.LocPath
	}
	if req.Code != "" {
		wit.Code = req.Code
	}
	res, err := replay.ReplayWitness(req.Doc, wit, wit.LocPath, wit.Code)
	if err != nil {
		var stale *replay.StaleError
		if errors.As(err, &stale) {
			writeError(w, http.StatusConflict, "STALE_WITNESS", err.Error(),
				map[string]any{"witnessProgramHash": stale.WitnessHash, "currentProgramHash": stale.CurrentHash})
			return
		}
		writeDocError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

// --- helpers ---

func decodeRequest[T any](w http.ResponseWriter, r *http.Request) (*T, error) {
	var req T
	r.Body = http.MaxBytesReader(w, r.Body, 4<<20)
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(&req); err != nil {
		writeError(w, http.StatusBadRequest, "BAD_JSON", "请求体不是合法 JSON: "+err.Error())
		return nil, err
	}
	return &req, nil
}

func writeDocError(w http.ResponseWriter, err error) {
	var de *lang.DocError
	if errors.As(err, &de) {
		writeError(w, http.StatusBadRequest, "DOC_INVALID", err.Error(), map[string]any{"errors": de.Errors})
		return
	}
	writeError(w, http.StatusInternalServerError, "INTERNAL", err.Error())
}

func writeError(w http.ResponseWriter, status int, code, message string, extra ...map[string]any) {
	body := map[string]any{"error": map[string]any{"code": code, "message": message}}
	if len(extra) > 0 && extra[0] != nil {
		for k, v := range extra[0] {
			body["error"].(map[string]any)[k] = v
		}
	}
	writeJSON(w, status, body)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func withCORS(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Access-Control-Allow-Origin", "*")
		w.Header().Set("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
		w.Header().Set("Access-Control-Allow-Headers", "Content-Type")
		if r.Method == http.MethodOptions {
			w.WriteHeader(http.StatusNoContent)
			return
		}
		next.ServeHTTP(w, r)
	})
}

func recoverer(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		defer func() {
			if rec := recover(); rec != nil {
				log.Printf("handler panic: %v", rec)
				writeError(w, http.StatusInternalServerError, "PANIC", "服务内部错误")
			}
		}()
		next.ServeHTTP(w, r)
	})
}

// contentTypeGuard ensures module scripts and styles are served with the right
// MIME type even on minimal hosts.
func contentTypeGuard(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".mjs") || strings.HasSuffix(r.URL.Path, ".js") {
			w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
		} else if strings.HasSuffix(r.URL.Path, ".css") {
			w.Header().Set("Content-Type", "text/css; charset=utf-8")
		} else if strings.HasSuffix(r.URL.Path, ".html") || r.URL.Path == "/" {
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
		}
		w.Header().Set("Cache-Control", "no-cache")
		next.ServeHTTP(w, r)
	})
}
