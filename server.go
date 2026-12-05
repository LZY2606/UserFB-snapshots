package main

import (
	"encoding/json"
	"log"
	"net/http"
	"sync"

	"lrlab/engine"
)

// grammarRequest is the common envelope for analyze / parse endpoints.
// It accepts either {"grammar": {...}, "tokens": [...]} or the flat
// materials/cases.json shape {"rules": [...], "tokens": [...]}.
type grammarRequest struct {
	Grammar *engine.GrammarInput `json:"grammar"`
	engine.GrammarInput
	Tokens    []string `json:"tokens"`
	MaxStates int      `json:"maxStates"`
	Mode      string   `json:"mode"`
	SessionID string   `json:"sessionId"`
	ChoiceKey string   `json:"choiceKey"`
}

func (r *grammarRequest) effectiveGrammar() *engine.GrammarInput {
	if r.Grammar != nil {
		return r.Grammar
	}
	g := r.GrammarInput // copy promoted fields
	return &g
}

// Service holds parser sessions and implements both the HTTP API and the
// stdio JSON transport used by test/checks.mjs when loopback binding is
// unavailable.
type Service struct {
	mu       sync.Mutex
	sessions map[string]*engine.Session
}

func newService() *Service {
	return &Service{sessions: map[string]*engine.Session{}}
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeAPIError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

func decodeRequest(w http.ResponseWriter, r *http.Request, dst any) bool {
	defer r.Body.Close()
	dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4<<20))
	if err := dec.Decode(dst); err != nil {
		writeAPIError(w, http.StatusBadRequest, "请求 JSON 解析失败："+err.Error())
		return false
	}
	return true
}

func (s *Service) analyze(req *grammarRequest) (map[string]any, error) {
	_, an, err := engine.Build(req.effectiveGrammar(), req.Tokens, req.MaxStates)
	if err != nil {
		return nil, err
	}
	return map[string]any{"ok": true, "analysis": an}, nil
}

func (s *Service) parseStart(req *grammarRequest) (map[string]any, error) {
	br, _, err := engine.Build(req.effectiveGrammar(), req.Tokens, req.MaxStates)
	if err != nil {
		return nil, err
	}
	mode := req.Mode
	if mode == "" {
		mode = "lalr"
	}
	sess, err := engine.NewSession(br, mode, req.Tokens)
	if err != nil {
		return nil, err
	}
	s.mu.Lock()
	s.sessions[sess.ID] = sess
	s.mu.Unlock()
	return map[string]any{"ok": true, "session": sess.View()}, nil
}

func (s *Service) parseStep(req *grammarRequest) (map[string]any, error) {
	if req.SessionID == "" {
		return nil, errBadRequest("缺少 sessionId")
	}
	s.mu.Lock()
	sess := s.sessions[req.SessionID]
	s.mu.Unlock()
	if sess == nil {
		return nil, errBadRequest("会话不存在或已过期，请重新开始解析")
	}
	view, err := sess.Step(req.ChoiceKey)
	if err != nil {
		return nil, err
	}
	return map[string]any{"ok": true, "session": view}, nil
}

type badRequest string

func (e badRequest) Error() string   { return string(e) }
func errBadRequest(msg string) error { return badRequest(msg) }

func (s *Service) handleAnalyze(w http.ResponseWriter, r *http.Request) {
	var req grammarRequest
	if !decodeRequest(w, r, &req) {
		return
	}
	out, err := s.analyze(&req)
	if err != nil {
		if _, ok := err.(badRequest); ok {
			writeAPIError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeAPIError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, out)
}

func (s *Service) handleParseStart(w http.ResponseWriter, r *http.Request) {
	var req grammarRequest
	if !decodeRequest(w, r, &req) {
		return
	}
	out, err := s.parseStart(&req)
	if err != nil {
		writeAPIError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, out)
}

func (s *Service) handleParseStep(w http.ResponseWriter, r *http.Request) {
	var req grammarRequest
	if !decodeRequest(w, r, &req) {
		return
	}
	out, err := s.parseStep(&req)
	if err != nil {
		writeAPIError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, out)
}

func (s *Service) handleExamples(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "examples": Examples()})
}

func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		log.Printf("%s %s", r.Method, r.URL.Path)
		next.ServeHTTP(w, r)
	})
}
