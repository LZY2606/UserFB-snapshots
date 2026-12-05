// Package server wires the patch core to the browser UI over a small
// stdlib-only HTTP API. The server binds localhost and serves the
// embedded offline assets.
package server

import (
	"encoding/json"
	"io/fs"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"

	"patchreview/internal/patch"
	"patchreview/web"
)

// Server holds the local workspace configuration.
type Server struct {
	Root     string
	StateDir string
}

// New creates a server. Root is the workspace base for relative paths;
// StateDir stores undo backups and the manifest.
func New(root, stateDir string) *Server {
	if root == "" {
		root = "."
	}
	if stateDir == "" {
		stateDir = filepath.Join(os.TempDir(), "patchreview-state")
	}
	absRoot, err := filepath.Abs(root)
	if err == nil {
		root = absRoot
	}
	return &Server{Root: root, StateDir: stateDir}
}

// Handler builds the http.Handler for the app.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/health", s.handleHealth)
	mux.HandleFunc("GET /api/tree", s.handleTree)
	mux.HandleFunc("GET /api/file", s.handleFile)
	mux.HandleFunc("POST /api/plan", s.handlePlan)
	mux.HandleFunc("POST /api/apply", s.handleApply)
	mux.HandleFunc("POST /api/undo", s.handleUndo)
	mux.Handle("GET /", http.FileServerFS(web.FS))
	return securityHeaders(logRequests(mux))
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok": true, "app": "patchreview", "root": s.Root, "stateDir": s.StateDir,
	})
}

// resolvePath turns a client path into an absolute disk path. Relative
// paths are anchored at the server root; absolute paths are honored
// because this is a single-user local tool.
func (s *Server) resolvePath(p string) string {
	p = strings.TrimSpace(p)
	if filepath.IsAbs(p) {
		return filepath.Clean(p)
	}
	return filepath.Clean(filepath.Join(s.Root, p))
}

type treeEntry struct {
	Path string `json:"path"` // slash-separated, relative to root
	Dir  bool   `json:"dir"`
}

var skipDirs = map[string]bool{
	".git": true, ".patchreview-state": true, "node_modules": true, ".build": true,
}

func (s *Server) handleTree(w http.ResponseWriter, r *http.Request) {
	dir := s.Root
	if q := r.URL.Query().Get("dir"); q != "" {
		dir = s.resolvePath(q)
	}
	entries := []treeEntry{}
	_ = filepath.WalkDir(dir, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		rel, rerr := filepath.Rel(s.Root, path)
		if rerr != nil {
			return nil
		}
		if rel == "." {
			return nil
		}
		parts := strings.Split(filepath.ToSlash(rel), "/")
		for _, part := range parts[:len(parts)-1] {
			if skipDirs[part] {
				return filepath.SkipDir
			}
		}
		if d.IsDir() && skipDirs[d.Name()] {
			return filepath.SkipDir
		}
		if d.IsDir() {
			entries = append(entries, treeEntry{Path: filepath.ToSlash(rel) + "/", Dir: true})
		} else {
			if len(entries) < 2000 {
				entries = append(entries, treeEntry{Path: filepath.ToSlash(rel), Dir: false})
			}
		}
		return nil
	})
	sort.Slice(entries, func(i, j int) bool { return entries[i].Path < entries[j].Path })
	writeJSON(w, http.StatusOK, map[string]any{"root": s.Root, "entries": entries})
}

func (s *Server) handleFile(w http.ResponseWriter, r *http.Request) {
	p := r.URL.Query().Get("path")
	if p == "" {
		writeError(w, http.StatusBadRequest, "缺少 path 参数")
		return
	}
	full := s.resolvePath(p)
	data, err := os.ReadFile(full)
	if err != nil {
		writeError(w, http.StatusNotFound, "读取文件失败: "+err.Error())
		return
	}
	lines := patch.SplitLines(data)
	views := patch.ToViews(lines)
	eofNewline := len(lines) > 0 && lines[len(lines)-1].EOL != ""
	writeJSON(w, http.StatusOK, map[string]any{
		"path": p, "absPath": full, "sha256": patch.SHA256Hex(data),
		"eofNewline": eofNewline, "lines": views,
	})
}

func (s *Server) decodeRequest(r *http.Request) (patch.ApplyRequest, bool) {
	var req patch.ApplyRequest
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(&req); err != nil {
		return req, false
	}
	if req.StateDir == "" {
		req.StateDir = s.StateDir
	}
	return req, true
}

func (s *Server) handlePlan(w http.ResponseWriter, r *http.Request) {
	req, ok := s.decodeRequest(r)
	if !ok {
		writeError(w, http.StatusBadRequest, "请求 JSON 解析失败")
		return
	}
	s.resolveRequestPaths(&req)
	plan, err := patch.Analyze(req)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, plan)
}

func (s *Server) handleApply(w http.ResponseWriter, r *http.Request) {
	req, ok := s.decodeRequest(r)
	if !ok {
		writeError(w, http.StatusBadRequest, "请求 JSON 解析失败")
		return
	}
	s.resolveRequestPaths(&req)
	rec, err := patch.Apply(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, rec)
}

// resolveRequestPaths anchors every session path at the server root so the
// core reads/writes the same absolute locations regardless of the
// process working directory.
func (s *Server) resolveRequestPaths(req *patch.ApplyRequest) {
	req.BasePath = s.resolvePath(req.BasePath)
	req.WorkPath = s.resolvePath(req.WorkPath)
	req.PatchPath = s.resolvePath(req.PatchPath)
}

func (s *Server) handleUndo(w http.ResponseWriter, r *http.Request) {
	var body struct {
		WorkPath string `json:"workPath"`
		StateDir string `json:"stateDir"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		writeError(w, http.StatusBadRequest, "请求 JSON 解析失败")
		return
	}
	if body.StateDir == "" {
		body.StateDir = s.StateDir
	}
	rec, err := patch.Undo(s.resolvePath(body.WorkPath), body.StateDir)
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, rec)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

type statusWriter struct {
	http.ResponseWriter
	status int
}

func (w *statusWriter) WriteHeader(code int) {
	w.status = code
	w.ResponseWriter.WriteHeader(code)
}

func logRequests(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		sw := &statusWriter{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(sw, r)
		if strings.HasPrefix(r.URL.Path, "/api/") {
			log.Printf("%s %s -> %d", r.Method, r.URL.RequestURI(), sw.status)
		}
	})
}

func securityHeaders(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'")
		next.ServeHTTP(w, r)
	})
}
