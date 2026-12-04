// Package webapi exposes the engine over a small local JSON HTTP API and
// serves the browser UI. All endpoints stay on localhost; nothing here talks
// to a real device or an external service.
package webapi

import (
	"embed"
	"encoding/json"
	"errors"
	"io/fs"
	"net/http"
	"strings"

	"protocast/internal/engine"
	"protocast/internal/model"
	"protocast/internal/store"
)

//go:embed web/*
var webFS embed.FS

type Server struct {
	eng    *engine.Engine
	router *http.ServeMux
}

func New(eng *engine.Engine) *Server {
	s := &Server{eng: eng, router: http.NewServeMux()}
	s.routes()
	return s
}

func (s *Server) Handler() http.Handler { return s.router }

func (s *Server) routes() {
	m := s.router
	m.HandleFunc("GET /api/prototypes", s.listPrototypes)
	m.HandleFunc("POST /api/prototypes", s.savePrototype)
	m.HandleFunc("GET /api/prototypes/{id}", s.getPrototype)
	m.HandleFunc("PUT /api/prototypes/{id}", s.savePrototype)
	m.HandleFunc("DELETE /api/prototypes/{id}", s.deletePrototype)
	m.HandleFunc("POST /api/seed", s.seedSample)

	m.HandleFunc("GET /api/sessions", s.listSessions)
	m.HandleFunc("POST /api/sessions", s.startSession)
	m.HandleFunc("GET /api/sessions/{id}", s.viewSession)
	m.HandleFunc("POST /api/sessions/{id}/press", s.press)
	m.HandleFunc("POST /api/sessions/{id}/rewind", s.rewind)

	m.HandleFunc("GET /api/requests", s.listRequests)
	m.HandleFunc("POST /api/requests/{id}/confirm", s.confirmRequest)

	sub, err := fs.Sub(webFS, "web")
	if err != nil {
		panic(err)
	}
	m.Handle("GET /", http.FileServerFS(sub))
}

type apiError struct{ msg string }

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeOK(w http.ResponseWriter, v any) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "data": v})
}

func writeErr(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]any{"ok": false, "error": err.Error()})
}

func decode(r *http.Request, v any) error {
	dec := json.NewDecoder(http.MaxBytesReader(nil, r.Body, 4<<20))
	dec.DisallowUnknownFields()
	if err := dec.Decode(v); err != nil {
		return errors.New("请求体解析失败: " + err.Error())
	}
	return nil
}

func (s *Server) listPrototypes(w http.ResponseWriter, r *http.Request) {
	writeOK(w, s.eng.ListPrototypes())
}

func (s *Server) getPrototype(w http.ResponseWriter, r *http.Request) {
	p, err := s.eng.GetPrototype(r.PathValue("id"))
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, p)
}

func (s *Server) savePrototype(w http.ResponseWriter, r *http.Request) {
	var p model.Prototype
	if err := decode(r, &p); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	if id := r.PathValue("id"); id != "" {
		p.ID = id
	}
	if strings.TrimSpace(p.ID) == "" {
		writeErr(w, http.StatusBadRequest, errors.New("原型缺少 ID"))
		return
	}
	if err := s.eng.SavePrototype(&p); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeOK(w, &p)
}

func (s *Server) deletePrototype(w http.ResponseWriter, r *http.Request) {
	if err := s.eng.DeletePrototype(r.PathValue("id")); err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, map[string]string{"id": r.PathValue("id")})
}

func (s *Server) seedSample(w http.ResponseWriter, r *http.Request) {
	p, err := s.eng.SeedSample()
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeOK(w, p)
}

func (s *Server) listSessions(w http.ResponseWriter, r *http.Request) {
	writeOK(w, s.eng.ListSessions())
}

func (s *Server) startSession(w http.ResponseWriter, r *http.Request) {
	var body struct {
		PrototypeID string `json:"prototype_id"`
	}
	if err := decode(r, &body); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	sess, err := s.eng.StartSession(body.PrototypeID)
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, sess)
}

func (s *Server) viewSession(w http.ResponseWriter, r *http.Request) {
	view, err := s.eng.View(r.PathValue("id"))
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, view)
}

func (s *Server) press(w http.ResponseWriter, r *http.Request) {
	var body struct {
		ButtonID string `json:"button_id"`
	}
	if err := decode(r, &body); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	res, err := s.eng.PressButton(r.PathValue("id"), body.ButtonID)
	if err != nil {
		s.mapErr(w, err)
		return
	}
	view, err := s.eng.View(r.PathValue("id"))
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, map[string]any{"step": res, "view": view})
}

func (s *Server) rewind(w http.ResponseWriter, r *http.Request) {
	var body struct {
		NodeID string `json:"node_id"`
	}
	if err := decode(r, &body); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	if _, err := s.eng.Rewind(r.PathValue("id"), body.NodeID); err != nil {
		s.mapErr(w, err)
		return
	}
	view, err := s.eng.View(r.PathValue("id"))
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, view)
}

func (s *Server) listRequests(w http.ResponseWriter, r *http.Request) {
	writeOK(w, map[string]any{
		"all":     s.eng.ListRequests(),
		"pending": s.eng.PendingRequests(),
	})
}

func (s *Server) confirmRequest(w http.ResponseWriter, r *http.Request) {
	rec, err := s.eng.ConfirmRequest(r.PathValue("id"))
	if err != nil {
		s.mapErr(w, err)
		return
	}
	writeOK(w, rec)
}

func (s *Server) mapErr(w http.ResponseWriter, err error) {
	if errors.Is(err, store.ErrNotFound) {
		writeErr(w, http.StatusNotFound, err)
		return
	}
	writeErr(w, http.StatusBadRequest, err)
}
