// Package server exposes the workbook over HTTP for the browser UI. The
// browser talks JSON to the same engine the CLI checks use; Go owns all
// workbook state and calculation.
package server

import (
	"encoding/json"
	"fmt"
	"io/fs"
	"net/http"
	"strings"
	"sync"

	"fingrid/internal/engine"
	"fingrid/internal/workbook"
)

// Server holds one workbook session. State changes are serialized.
type Server struct {
	mu   sync.Mutex
	sess *engine.Session
	web  fs.FS
}

func New(webFS fs.FS) *Server {
	s := &Server{web: webFS, sess: engine.NewSession()}
	if err := workbook.LoadSample(s.sess); err != nil {
		fmt.Printf("样例工作簿未能加载：%v\n", err)
	}
	return s
}

type request struct {
	Op   string `json:"op"`
	Cell string `json:"cell"`
	From string `json:"from"`
	To   string `json:"to"`
	Text string `json:"text"`
}

type response struct {
	OK      bool         `json:"ok"`
	Message string       `json:"message,omitempty"`
	Label   string       `json:"label,omitempty"`
	State   *engine.View `json:"state"`
}

func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	path := strings.TrimPrefix(r.URL.Path, "/")
	switch {
	case path == "" || path == "index.html":
		s.serveStatic(w, r, "index.html")
	case path == "app.js" || path == "style.css":
		s.serveStatic(w, r, path)
	case path == "api/state":
		s.handleState(w, r)
	case path == "api/action":
		s.handleAction(w, r)
	default:
		http.NotFound(w, r)
	}
}

func (s *Server) serveStatic(w http.ResponseWriter, r *http.Request, name string) {
	data, err := fs.ReadFile(s.web, name)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	switch {
	case strings.HasSuffix(name, ".js"):
		w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
	case strings.HasSuffix(name, ".css"):
		w.Header().Set("Content-Type", "text/css; charset=utf-8")
	case strings.HasSuffix(name, ".html"):
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
	}
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, response{OK: true, State: s.sess.View()})
}

func (s *Server) handleAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	var req request
	dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20))
	if err := dec.Decode(&req); err != nil {
		writeJSON(w, response{OK: false, Message: "请求 JSON 无效"})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	resp := response{}
	switch req.Op {
	case "edit":
		c, err := engine.ParseCoord(req.Cell)
		if err != nil {
			resp = response{Message: "无效单元格：" + req.Cell}
			break
		}
		er := s.sess.Edit(c, req.Text)
		resp = response{OK: er.OK, Message: er.Message, Label: er.Label}
	case "clear":
		c, err := engine.ParseCoord(req.Cell)
		if err != nil {
			resp = response{Message: "无效单元格：" + req.Cell}
			break
		}
		er := s.sess.ClearCell(c)
		resp = response{OK: er.OK, Message: er.Message, Label: er.Label}
	case "move":
		from, err1 := engine.ParseCoord(req.From)
		to, err2 := engine.ParseCoord(req.To)
		if err1 != nil || err2 != nil {
			resp = response{Message: "无效移动地址"}
			break
		}
		er := s.sess.Move(from, to)
		resp = response{OK: er.OK, Message: er.Message, Label: er.Label}
	case "undo":
		er := s.sess.Undo()
		resp = response{OK: er.OK, Message: er.Message, Label: er.Label}
	case "redo":
		er := s.sess.Redo()
		resp = response{OK: er.OK, Message: er.Message, Label: er.Label}
	case "reset":
		s.sess.Reset()
		if err := workbook.LoadSample(s.sess); err != nil {
			resp = response{Message: err.Error()}
		} else {
			resp = response{OK: true, Label: "重置为样例工作簿"}
		}
	default:
		resp = response{Message: "未知操作：" + req.Op}
	}
	resp.State = s.sess.View()
	writeJSON(w, resp)
}

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}
