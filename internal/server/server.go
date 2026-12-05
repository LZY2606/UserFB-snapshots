// Package server wires the checker and independent replayer to a small
// standard-library HTTP service and serves the native browser editor.
package server

import (
	"encoding/json"
	"io"
	"log"
	"net/http"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
	"borrowcheck/internal/replay"
)

// Server holds the web asset directory.
type Server struct {
	WebDir string
}

// New creates a server serving web assets from webDir.
func New(webDir string) *Server {
	return &Server{WebDir: webDir}
}

// Handler builds the mux.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("POST /api/check", s.handleCheck)
	mux.HandleFunc("POST /api/trace", s.handleTrace)
	mux.HandleFunc("POST /api/replay", s.handleReplay)
	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, _ *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "borrowcheck"})
	})
	mux.Handle("GET /", http.FileServer(http.Dir(s.WebDir)))
	return logging(mux)
}

func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		next.ServeHTTP(w, r)
		if r.URL.Path != "/healthz" {
			log.Printf("%s %s", r.Method, r.URL.Path)
		}
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeAPIError(w http.ResponseWriter, status int, code, message string) {
	writeJSON(w, status, map[string]any{"error": map[string]string{"code": code, "message": message}})
}

const maxBody = 2 << 20

func decodeBody(w http.ResponseWriter, r *http.Request, v any) bool {
	r.Body = http.MaxBytesReader(w, r.Body, maxBody)
	if err := json.NewDecoder(r.Body).Decode(v); err != nil {
		writeAPIError(w, http.StatusBadRequest, "bad-json", "请求体不是合法 JSON: "+err.Error())
		return false
	}
	return true
}

// handleCheck runs the full all-valuations analysis.
func (s *Server) handleCheck(w http.ResponseWriter, r *http.Request) {
	var p lang.Program
	if !decodeBody(w, r, &p) {
		return
	}
	if err := lang.Prepare(&p); err != nil {
		writeAPIError(w, http.StatusBadRequest, "parse", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, analyze.Analyze(&p))
}

type traceRequest struct {
	Program    lang.Program    `json:"program"`
	Assignment map[string]bool `json:"assignment"`
}

// handleTrace returns the step-by-step trace for one explicit assignment.
func (s *Server) handleTrace(w http.ResponseWriter, r *http.Request) {
	var req traceRequest
	if !decodeBody(w, r, &req) {
		return
	}
	if err := lang.Prepare(&req.Program); err != nil {
		writeAPIError(w, http.StatusBadRequest, "parse", err.Error())
		return
	}
	for f := range req.Assignment {
		known := false
		for _, declared := range req.Program.Flags {
			if declared == f {
				known = true
				break
			}
		}
		if !known {
			writeAPIError(w, http.StatusBadRequest, "bad-flag", "未知开关 "+f)
			return
		}
	}
	tr := analyze.Run(&req.Program, req.Assignment)
	writeJSON(w, http.StatusOK, map[string]any{
		"programHash": lang.Hash(&req.Program),
		"flags":       req.Program.Flags,
		"rank":        lang.RankOfAssignment(req.Program.Flags, req.Assignment),
		"trace":       tr,
	})
}

type replayRequest struct {
	Program json.RawMessage `json:"program"`
	Loc     int             `json:"loc"`
	Witness struct {
		ProgramHash string          `json:"programHash"`
		Assignment  map[string]bool `json:"assignment"`
	} `json:"witness"`
}

// handleReplay independently replays a witness against the supplied program.
// A witness whose programHash belongs to another program version is refused:
// old witnesses must never act on edited instructions.
func (s *Server) handleReplay(w http.ResponseWriter, r *http.Request) {
	var req replayRequest
	if !decodeBody(w, r, &req) {
		return
	}
	if len(req.Program) == 0 {
		writeAPIError(w, http.StatusBadRequest, "bad-request", "缺少 program")
		return
	}
	var p lang.Program
	if err := json.Unmarshal(req.Program, &p); err != nil {
		writeAPIError(w, http.StatusBadRequest, "bad-json", err.Error())
		return
	}
	if err := lang.Prepare(&p); err != nil {
		writeAPIError(w, http.StatusBadRequest, "parse", err.Error())
		return
	}
	hash := lang.Hash(&p)
	if req.Witness.ProgramHash != "" && req.Witness.ProgramHash != hash {
		writeJSON(w, http.StatusOK, replay.Verdict{
			Stale:      true,
			Reproduces: false,
			Loc:        req.Loc,
			Note:       "见证的 programHash 与当前（已编辑）程序不一致：旧见证不能再作用于新指令，请重新运行检查生成新见证。",
		})
		return
	}
	v, err := replay.Replay(req.Program, req.Witness.Assignment, req.Loc)
	if err != nil {
		writeAPIError(w, http.StatusBadRequest, "replay", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, v)
}

// ReadBody is a small helper used by the CLI entry.
func ReadBody(r *http.Request) []byte {
	b, _ := io.ReadAll(io.LimitReader(r.Body, maxBody))
	return b
}
