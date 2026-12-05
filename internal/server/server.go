// Package server exposes the editor as a static site plus a small JSON API.
// Local only: no external translation service is contacted.
package server

import (
	"encoding/json"
	"errors"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"

	"editor/internal/state"
	"editor/internal/store"
)

type Server struct {
	Web  string
	Docs *store.Store
	mux  *http.ServeMux
}

func New(webDir string, docs *store.Store) (*Server, error) {
	if _, err := os.Stat(filepath.Join(webDir, "index.html")); err != nil {
		return nil, err
	}
	s := &Server{Web: webDir, Docs: docs, mux: http.NewServeMux()}
	s.routes()
	return s, nil
}

func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) { s.mux.ServeHTTP(w, r) }

func (s *Server) routes() {
	s.mux.HandleFunc("/api/docs", s.handleDocs)
	s.mux.HandleFunc("/api/docs/", s.handleDoc)
	s.mux.HandleFunc("/api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]string{"status": "ok", "encoding": "course-custom"})
	})
	s.mux.HandleFunc("/", s.handleStatic)
}

func (s *Server) handleDocs(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		list, err := s.Docs.List()
		if err != nil {
			writeError(w, http.StatusInternalServerError, err)
			return
		}
		writeJSON(w, http.StatusOK, list)
	case http.MethodPost, http.MethodPut:
		s.saveDocument(w, r, "")
	default:
		w.Header().Set("Allow", "GET, POST")
		writeError(w, http.StatusMethodNotAllowed, errors.New("method not allowed"))
	}
}

func (s *Server) handleDoc(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimPrefix(r.URL.Path, "/api/docs/")
	if id == "" || strings.Contains(id, "/") {
		writeError(w, http.StatusNotFound, errors.New("missing document id"))
		return
	}
	switch r.Method {
	case http.MethodGet:
		doc, err := s.Docs.Load(id)
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, err)
			return
		}
		if err != nil {
			writeError(w, http.StatusInternalServerError, err)
			return
		}
		writeJSON(w, http.StatusOK, doc)
	case http.MethodPut, http.MethodPost:
		s.saveDocument(w, r, id)
	case http.MethodDelete:
		if err := s.Docs.Delete(id); err != nil {
			if errors.Is(err, store.ErrNotFound) {
				writeError(w, http.StatusNotFound, err)
				return
			}
			writeError(w, http.StatusInternalServerError, err)
			return
		}
		w.WriteHeader(http.StatusNoContent)
	default:
		w.Header().Set("Allow", "GET, PUT, DELETE")
		writeError(w, http.StatusMethodNotAllowed, errors.New("method not allowed"))
	}
}

func (s *Server) saveDocument(w http.ResponseWriter, r *http.Request, id string) {
	body, err := io.ReadAll(io.LimitReader(r.Body, 4<<20))
	if err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	doc, err := state.Validate(body)
	if err != nil {
		writeError(w, http.StatusUnprocessableEntity, err)
		return
	}
	if id != "" {
		doc.ID = id
	}
	if doc.ID == "" {
		writeError(w, http.StatusBadRequest, errors.New("document id is required"))
		return
	}
	saved, err := s.Docs.Save(store.Document{
		Schema:       doc.Schema,
		ID:           doc.ID,
		Name:         doc.Name,
		Rules:        doc.Rules,
		RulesVersion: doc.RulesVersion,
		Text:         doc.Text,
		Choices:      toStoreChoices(doc.Choices),
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, saved)
}

func toStoreChoices(in []state.Choice) []store.Choice {
	out := make([]store.Choice, 0, len(in))
	for _, c := range in {
		out = append(out, store.Choice{Cells: c.Cells, Source: c.Source, Candidates: c.Candidates, DecidedAt: c.DecidedAt})
	}
	return out
}

func (s *Server) handleStatic(w http.ResponseWriter, r *http.Request) {
	rel := strings.TrimPrefix(r.URL.Path, "/")
	if rel == "" {
		rel = "index.html"
	}
	if strings.Contains(rel, "..") {
		writeError(w, http.StatusBadRequest, errors.New("invalid path"))
		return
	}
	full := filepath.Join(s.Web, filepath.Clean(rel))
	if strings.HasPrefix(rel, "api/") {
		writeError(w, http.StatusNotFound, errors.New("not found"))
		return
	}
	info, err := os.Stat(full)
	if err != nil || info.IsDir() {
		writeError(w, http.StatusNotFound, errors.New("not found"))
		return
	}
	switch {
	case strings.HasSuffix(rel, ".js"):
		w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
	case strings.HasSuffix(rel, ".css"):
		w.Header().Set("Content-Type", "text/css; charset=utf-8")
	case strings.HasSuffix(rel, ".html"), rel == "index.html":
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
	default:
		w.Header().Set("Content-Type", "application/octet-stream")
	}
	w.Header().Set("Cache-Control", "no-store")
	http.ServeFile(w, r, full)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	if err := json.NewEncoder(w).Encode(v); err != nil {
		log.Printf("encode response: %v", err)
	}
}

func writeError(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]string{"error": err.Error()})
}
