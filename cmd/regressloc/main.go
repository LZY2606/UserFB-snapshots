package main

import (
	"encoding/json"
	"flag"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"

	"regressloc/internal/regressloc"
)

type server struct {
	mu      sync.Mutex
	state   *regressloc.Session
	dataDir string
}

func main() {
	addr := flag.String("addr", "127.0.0.1:7777", "监听地址（仅本地回环）")
	dataDir := flag.String("data", "data", "保存调查的目录")
	flag.Parse()

	srv := &server{}
	routes := newMux(srv)

	if err := os.MkdirAll(*dataDir, 0o755); err != nil {
		log.Fatal(err)
	}
	srv.dataDir = mustAbs(*dataDir)

	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatalf("监听失败：%v（本地端口绑定可能被沙箱禁止；可用 -addr 换端口）", err)
	}
	log.Printf("回归定位应用运行在 http://%s/", ln.Addr())
	log.Printf("调查保存目录：%s", srv.dataDir)
	if err := http.Serve(ln, routes); err != nil {
		log.Fatal(err)
	}
}

// newMux wires every endpoint; reused by the HTTP tests.
func newMux(srv *server) *http.ServeMux {
	routes := http.NewServeMux()
	routes.Handle("/", srv.handleIndex())
	routes.HandleFunc("/api/state", srv.handleState)
	routes.HandleFunc("/api/load", srv.handleLoad)
	routes.HandleFunc("/api/open", srv.handleOpen)
	routes.HandleFunc("/api/action", srv.handleAction)
	routes.HandleFunc("/api/skip", srv.handleSkip)
	routes.HandleFunc("/api/unskip", srv.handleUnskip)
	routes.HandleFunc("/api/cancel", srv.handleCancel)
	routes.HandleFunc("/api/release", srv.handleRelease)
	routes.HandleFunc("/api/graph", srv.handleGraph)
	routes.HandleFunc("/api/save", srv.handleSave)
	routes.HandleFunc("/api/saved", srv.handleSaved)
	return routes
}

func mustAbs(p string) string {
	abs, err := filepath.Abs(p)
	if err != nil {
		return p
	}
	return abs
}

// handleIndex serves the single-page UI from the embedded web directory with
// a restrictive CSP: the page may only talk to this same local origin.
func (s *server) handleIndex() http.Handler {
	sub, err := fs.Sub(webFS, "web")
	if err != nil {
		panic(err)
	}
	files := http.FileServer(http.FS(sub))
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Security-Policy",
			"default-src 'none'; style-src 'self'; script-src 'self'; img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Referrer-Policy", "no-referrer")
		files.ServeHTTP(w, r)
	})
}

func (s *server) decode(w http.ResponseWriter, r *http.Request, v any) bool {
	if r.Method != http.MethodPost {
		writeErr(w, http.StatusMethodNotAllowed, "需要 POST")
		return false
	}
	r.Body = http.MaxBytesReader(w, r.Body, 4<<20)
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(v); err != nil {
		writeErr(w, http.StatusBadRequest, "请求 JSON 无效："+err.Error())
		return false
	}
	return true
}

type loadRequest struct {
	Parents map[string][]string `json:"parents"`
	Good    []string            `json:"good"`
	Bad     []string            `json:"bad"`
	Skipped []string            `json:"skipped"`
	Oracle  map[string]string   `json:"oracle"`
}

func (s *server) handleLoad(w http.ResponseWriter, r *http.Request) {
	var req loadRequest
	if !s.decode(w, r, &req) {
		return
	}
	oracle := map[string]regressloc.Verdict{}
	for id, raw := range req.Oracle {
		v, err := regressloc.ParseVerdict(raw)
		if err != nil || v == regressloc.Unknown {
			writeErr(w, http.StatusBadRequest, "可释放结果必须是 pass 或 fail："+id)
			return
		}
		oracle[id] = v
	}
	sess, err := regressloc.NewSessionWithOracle(req.Parents, req.Good, req.Bad, req.Skipped, oracle)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	s.mu.Lock()
	s.state = sess
	s.mu.Unlock()
	writeJSON(w, sess.Snapshot())
}

type actionRequest struct {
	Kind    string `json:"kind"`
	Node    string `json:"node"`
	Verdict string `json:"verdict"`
	Note    string `json:"note"`
}

func (s *server) handleAction(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	v, err := regressloc.ParseVerdict(req.Verdict)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	if err := s.state.Apply(regressloc.EventTest, req.Node, v, req.Note); err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, s.state.Snapshot())
}

func (s *server) handleSkip(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	if err := s.state.Apply(regressloc.EventSkip, req.Node, regressloc.Unknown, req.Note); err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, s.state.Snapshot())
}

func (s *server) handleUnskip(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	if err := s.state.Apply(regressloc.EventUnskip, req.Node, regressloc.Unknown, req.Note); err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, s.state.Snapshot())
}

func (s *server) handleCancel(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	if err := s.state.Apply(regressloc.EventCancel, req.Node, regressloc.Unknown, req.Note); err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, s.state.Snapshot())
}

func (s *server) handleRelease(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	if err := s.state.Apply(regressloc.EventRelease, req.Node, regressloc.Unknown, req.Note); err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, s.state.Snapshot())
}

type graphRequest struct {
	Parents map[string][]string `json:"parents"`
	Note    string              `json:"note"`
}

func (s *server) handleGraph(w http.ResponseWriter, r *http.Request) {
	var req graphRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "先载入一张提交图")
		return
	}
	snap, err := s.state.EditGraph(req.Parents, req.Note)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, snap)
}

func (s *server) handleSave(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeErr(w, http.StatusConflict, "还没有可保存的调查")
		return
	}
	name := sanitizeName(req.Note)
	if name == "" {
		name = s.state.ID
	}
	s.state.RecordSave(name)
	path := filepath.Join(s.dataDir, name+".json")
	if err := s.state.Save(path); err != nil {
		writeErr(w, http.StatusInternalServerError, "保存失败："+err.Error())
		return
	}
	writeJSON(w, map[string]any{"saved": path, "snapshot": s.state.Snapshot()})
}

// sanitizeName keeps save names to a single safe path element.
func sanitizeName(raw string) string {
	name := strings.TrimSpace(raw)
	name = filepath.Base(filepath.ToSlash(name))
	if name == "." || name == ".." || name == "/" {
		return ""
	}
	return strings.Map(func(r rune) rune {
		switch r {
		case '/', '\\', ':', '*', '?', '"', '<', '>', '|', 0:
			return '_'
		}
		return r
	}, name)
}

func (s *server) handleSaved(w http.ResponseWriter, r *http.Request) {
	entries, err := os.ReadDir(s.dataDir)
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err.Error())
		return
	}
	items := []map[string]any{}
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		info, err := e.Info()
		if err != nil {
			continue
		}
		items = append(items, map[string]any{"name": strings.TrimSuffix(e.Name(), ".json"), "modified": info.ModTime().UTC().Format("2006-01-02T15:04:05Z07:00")})
	}
	writeJSON(w, map[string]any{"items": items})
}

func (s *server) handleOpen(w http.ResponseWriter, r *http.Request) {
	var req actionRequest
	if !s.decode(w, r, &req) {
		return
	}
	name := sanitizeName(req.Note)
	if name == "" {
		writeErr(w, http.StatusBadRequest, "保存名称无效")
		return
	}
	sess, err := regressloc.LoadSession(filepath.Join(s.dataDir, name+".json"))
	if err != nil {
		writeErr(w, http.StatusNotFound, "无法打开保存的调查："+err.Error())
		return
	}
	s.mu.Lock()
	s.state = sess
	s.mu.Unlock()
	writeJSON(w, sess.Snapshot())
}

func (s *server) handleState(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeErr(w, http.StatusMethodNotAllowed, "需要 GET")
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state == nil {
		writeJSON(w, map[string]any{"session": nil, "analysis": nil, "saved": s.listSaved()})
		return
	}
	writeJSON(w, map[string]any{"session": s.state, "analysis": mustAnalyze(s.state), "saved": s.listSaved()})
}

func (s *server) listSaved() []map[string]any {
	items := []map[string]any{}
	entries, err := os.ReadDir(s.dataDir)
	if err != nil {
		return items
	}
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		info, err := e.Info()
		if err != nil {
			continue
		}
		items = append(items, map[string]any{"name": strings.TrimSuffix(e.Name(), ".json"), "modified": info.ModTime().UTC().Format("2006-01-02T15:04:05Z07:00")})
	}
	return items
}

func mustAnalyze(s *regressloc.Session) any {
	a, err := s.Analyze()
	if err != nil {
		return map[string]any{"error": err.Error()}
	}
	return a
}

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	if err := json.NewEncoder(w).Encode(v); err != nil {
		log.Printf("encode: %v", err)
	}
}

func writeErr(w http.ResponseWriter, code int, msg string) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(map[string]string{"error": msg})
}
