package main

import (
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"path"
	"strings"

	"faultlab/internal/sim"
)

//go:embed web
var webFiles embed.FS

// handler wires the virtual-network engine to a small JSON API and serves the
// offline drill UI. It never contacts a real origin server.
type handler struct {
	engine *sim.Engine
	ui     http.Handler
}

func newHandler() *handler {
	sub, err := fs.Sub(webFiles, "web")
	if err != nil {
		panic(err)
	}
	return &handler{engine: sim.NewEngine(), ui: newUIFileServer(sub)}
}

func newUIFileServer(fsys fs.FS) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		name := strings.TrimPrefix(path.Clean("/"+r.URL.Path), "/")
		if name == "" || name == "index.html" {
			name = "index.html"
		}
		data, err := fs.ReadFile(fsys, name)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		switch path.Ext(name) {
		case ".html":
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
		case ".css":
			w.Header().Set("Content-Type", "text/css; charset=utf-8")
		case ".js", ".mjs":
			w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
		case ".json":
			w.Header().Set("Content-Type", "application/json")
		case ".svg":
			w.Header().Set("Content-Type", "image/svg+xml")
		}
		_, _ = w.Write(data)
	})
}

func (h *handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if strings.HasPrefix(r.URL.Path, "/api/") {
		h.api(w, r)
		return
	}
	h.ui.ServeHTTP(w, r)
}

type apiError struct {
	OK    bool   `json:"ok"`
	Error string `json:"error"`
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func (h *handler) api(w http.ResponseWriter, r *http.Request) {
	parts := strings.Split(strings.Trim(r.URL.Path, "/"), "/")
	// parts: api sessions [id] [action]
	switch {
	case len(parts) == 2 && parts[1] == "sessions" && r.Method == http.MethodPost:
		h.createSession(w, r)
	case len(parts) == 2 && parts[1] == "sessions" && r.Method == http.MethodGet:
		writeJSON(w, 200, map[string]any{"ok": true, "ids": h.engine.List()})
	case len(parts) == 2 && parts[1] == "script" && r.Method == http.MethodGet:
		writeJSON(w, 200, map[string]any{"ok": true, "script": sim.MustDefaultScript()})
	case len(parts) == 3 && parts[1] == "sessions" && r.Method == http.MethodGet:
		s, ok := h.engine.Get(parts[2])
		if !ok {
			writeJSON(w, 404, apiError{false, "unknown session"})
			return
		}
		writeJSON(w, 200, map[string]any{"ok": true, "state": s.State()})
	case len(parts) == 4 && parts[1] == "sessions" && parts[3] == "action" && r.Method == http.MethodPost:
		h.action(w, r, parts[2])
	default:
		writeJSON(w, 404, apiError{false, "no such endpoint"})
	}
}

func (h *handler) createSession(w http.ResponseWriter, r *http.Request) {
	body, err := io.ReadAll(io.LimitReader(r.Body, 1<<20))
	if err != nil {
		writeJSON(w, 400, apiError{false, "cannot read body"})
		return
	}
	script := sim.MustDefaultScript()
	if len(strings.TrimSpace(string(body))) > 0 {
		var req struct {
			Script json.RawMessage `json:"script"`
		}
		if err := json.Unmarshal(body, &req); err != nil {
			writeJSON(w, 400, apiError{false, "invalid JSON body"})
			return
		}
		if len(req.Script) > 0 {
			parsed, err := sim.ParseScript(req.Script)
			if err != nil {
				writeJSON(w, 400, apiError{false, err.Error()})
				return
			}
			script = parsed
		}
	}
	s, err := h.engine.Create(script)
	if err != nil {
		writeJSON(w, 400, apiError{false, err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "id": s.ID, "state": s.State()})
}

type actionRequest struct {
	Action  string `json:"action"`
	Request string `json:"request"`
	To      *int64 `json:"to"`
	By      *int64 `json:"by"`
	Paused  *bool  `json:"paused"`
}

func (h *handler) action(w http.ResponseWriter, r *http.Request, id string) {
	s, ok := h.engine.Get(id)
	if !ok {
		writeJSON(w, 404, apiError{false, "unknown session"})
		return
	}
	var req actionRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); err != nil && !errors.Is(err, io.EOF) {
		writeJSON(w, 400, apiError{false, "invalid JSON body"})
		return
	}
	var err error
	var payload = map[string]any{"ok": true}
	switch req.Action {
	case "start":
		err = s.Start(req.Request)
	case "retry":
		err = s.Retry(req.Request)
	case "cancel":
		err = s.Cancel(req.Request)
	case "late-complete":
		err = s.InjectLateComplete(req.Request)
	case "advance":
		if req.By != nil {
			_, err = s.AdvanceBy(*req.By)
		} else if req.To != nil {
			_, err = s.Advance(*req.To)
		} else {
			next, ok := s.NextDue()
			if !ok {
				err = errors.New("no events are pending; start a download first")
				break
			}
			_, err = s.Advance(next)
		}
	case "pause":
		if req.Paused == nil {
			err = errors.New("pause needs a paused boolean")
			break
		}
		s.Pause(*req.Paused)
	case "replay":
		var rep sim.SequenceReplay
		rep, err = s.Replay()
		payload["replay"] = rep
	case "reset":
		// A fresh session is the cleanest reset; the panel creates a new one.
		err = errors.New("use POST /api/sessions to start a fresh drill")
	default:
		err = fmt.Errorf("unknown action %q", req.Action)
	}
	if err != nil {
		writeJSON(w, 400, apiError{false, err.Error()})
		return
	}
	payload["state"] = s.State()
	writeJSON(w, 200, payload)
}
