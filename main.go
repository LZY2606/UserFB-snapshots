package main

import (
	"bufio"
	"bytes"
	"embed"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"regexp"
	"sync"
)

//go:embed static slides decks.json
var assets embed.FS

type deckPreset struct {
	Name   string   `json:"name"`
	Slides []string `json:"slides"`
}

type decksFile struct {
	Decks []deckPreset      `json:"decks"`
	Notes map[string]string `json:"notes"`
}

type server struct {
	mu       sync.Mutex
	core     *Core
	notes    map[string]string
	decks    []deckPreset
	hub      map[chan []byte]struct{}
	dataFile string
}

var slideID = regexp.MustCompile(`^[a-z0-9-]{1,32}$`)

func main() {
	addr := flag.String("addr", ":8080", "listen address")
	dataDir := flag.String("data", "data", "state directory for restart recovery")
	stdio := flag.Bool("stdio", false, "serve the same handlers over stdin/stdout JSON lines (no sockets, for automated checks)")
	flag.Parse()

	s := newServer(*dataDir)
	mux := newMux(s)

	if *stdio {
		runStdio(mux)
		return
	}

	log.Printf("投屏端:   http://localhost%s/screen", *addr)
	log.Printf("遥控端:   http://localhost%s/remote", *addr)
	log.Printf("控制面板: http://localhost%s/control", *addr)
	log.Fatal(http.ListenAndServe(*addr, mux))
}

func newServer(dataDir string) *server {
	var df decksFile
	b, err := assets.ReadFile("decks.json")
	if err != nil {
		log.Fatal(err)
	}
	if err := json.Unmarshal(b, &df); err != nil {
		log.Fatal(err)
	}

	s := &server{
		core:     NewCore(),
		notes:    df.Notes,
		decks:    df.Decks,
		hub:      map[chan []byte]struct{}{},
		dataFile: filepath.Join(dataDir, "state.json"),
	}
	if err := os.MkdirAll(dataDir, 0o755); err != nil {
		log.Fatal(err)
	}
	if raw, err := os.ReadFile(s.dataFile); err == nil {
		if err := json.Unmarshal(raw, s.core); err != nil {
			log.Fatalf("状态文件损坏: %v", err)
		}
		s.core.ensure()
		log.Printf("已从 %s 恢复：版本=%d 当前页=%q 待确认=%d",
			s.dataFile, s.core.Revision, s.core.Current, len(s.core.Pending))
	} else if len(s.decks) > 0 {
		s.core.ChangeDeck(s.decks[0].Slides)
		s.saveLocked()
	}
	return s
}

func newMux(s *server) *http.ServeMux {
	mux := http.NewServeMux()
	mux.HandleFunc("/", s.handleIndex)
	mux.HandleFunc("/screen", s.staticHTML("static/screen.html"))
	mux.HandleFunc("/remote", s.staticHTML("static/remote.html"))
	mux.HandleFunc("/control", s.staticHTML("static/control.html"))
	mux.HandleFunc("/slides/", s.handleSlide)
	mux.HandleFunc("/events", s.handleEvents)
	mux.HandleFunc("/api/state", s.handleState)
	mux.HandleFunc("/api/command", s.handleCommand)
	mux.HandleFunc("/api/ack", s.handleAck)
	mux.HandleFunc("/api/deck", s.handleDeck)
	mux.HandleFunc("/api/decks", s.handleDecks)
	mux.HandleFunc("/api/settings", s.handleSettings)
	mux.HandleFunc("/api/note", s.handleNote)
	return mux
}

// runStdio 通过标准输入输出驱动同一套 HTTP 处理器（httptest 内存请求，不监听端口），
// 供自动化检查在禁止绑定端口的沙箱中调用真实实现。
// 请求行：{"id":1,"method":"POST","path":"/api/command","body":{...}}
// 响应行：{"id":1,"status":200,"body":"..."}
func runStdio(mux *http.ServeMux) {
	type request struct {
		ID     int             `json:"id"`
		Method string          `json:"method"`
		Path   string          `json:"path"`
		Body   json.RawMessage `json:"body"`
	}
	type response struct {
		ID     int    `json:"id"`
		Status int    `json:"status"`
		Body   string `json:"body"`
	}
	sc := bufio.NewScanner(os.Stdin)
	sc.Buffer(make([]byte, 0, 1<<20), 1<<20)
	enc := json.NewEncoder(os.Stdout)
	for sc.Scan() {
		line := sc.Bytes()
		if len(line) == 0 {
			continue
		}
		var req request
		if err := json.Unmarshal(line, &req); err != nil {
			enc.Encode(response{Status: 400, Body: `{"error":"bad_stdio_request"}`})
			continue
		}
		method := req.Method
		if method == "" {
			method = http.MethodGet
		}
		r := httptest.NewRequest(method, req.Path, bytes.NewReader(req.Body))
		if len(req.Body) > 0 {
			r.Header.Set("Content-Type", "application/json")
		}
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, r)
		enc.Encode(response{ID: req.ID, Status: rec.Code, Body: rec.Body.String()})
	}
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(v)
}

func errObj(msg string) map[string]any { return map[string]any{"error": msg} }

// networkUp 模拟“本机网络”开关：断线时投屏/遥控的 SSE、指令、确认、
// 备注与幻灯片接口全部不可用；控制面板的 state/settings 保持可用以便恢复。
func (s *server) networkUp() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.core.NetworkUp
}

func (s *server) gate(w http.ResponseWriter) bool {
	if !s.networkUp() {
		writeJSON(w, http.StatusServiceUnavailable, errObj("network_down"))
		return false
	}
	return true
}

func (s *server) handleIndex(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	s.staticHTML("static/index.html")(w, r)
}

func (s *server) staticHTML(name string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		b, err := assets.ReadFile(name)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Write(b)
	}
}

func (s *server) handleSlide(w http.ResponseWriter, r *http.Request) {
	if !s.gate(w) {
		return
	}
	id := r.URL.Path[len("/slides/"):]
	if !slideID.MatchString(id) {
		http.NotFound(w, r)
		return
	}
	b, err := assets.ReadFile("slides/" + id + ".html")
	if err != nil {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Write(b)
}

// snapshotLocked 生成广播/查询用状态快照；不含备注，投屏端拿不到备注。
func (s *server) snapshotLocked() []byte {
	c := s.core
	pending := c.Pending
	if pending == nil {
		pending = []Command{}
	}
	slides := c.Slides
	if slides == nil {
		slides = []string{}
	}
	confirmed := c.ConfirmedIDs
	if confirmed == nil {
		confirmed = []string{}
	}
	b, _ := json.Marshal(map[string]any{
		"revision":       c.Revision,
		"slides":         slides,
		"current":        c.Current,
		"pending":        pending,
		"last_confirmed": c.LastConfirmed,
		"confirmed_ids":  confirmed,
		"network_up":     c.NetworkUp,
		"auto_ack":       c.AutoAck,
		"ack_delay_ms":   c.AckDelayMs,
	})
	return b
}

func (s *server) broadcastLocked() {
	msg := append([]byte("event: state\ndata: "), s.snapshotLocked()...)
	msg = append(msg, '\n', '\n')
	for ch := range s.hub {
		select {
		case ch <- msg:
		default:
		}
	}
}

func (s *server) saveLocked() {
	b, err := json.MarshalIndent(s.core, "", "  ")
	if err != nil {
		return
	}
	tmp := s.dataFile + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err == nil {
		os.Rename(tmp, s.dataFile)
	}
}

func (s *server) handleEvents(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	fl, _ := w.(http.Flusher)

	s.mu.Lock()
	if !s.core.NetworkUp {
		// 模拟断线：立即结束响应，浏览器 EventSource 会自动重连。
		s.mu.Unlock()
		fmt.Fprintf(w, "retry: 1000\n\n")
		if fl != nil {
			fl.Flush()
		}
		return
	}
	ch := make(chan []byte, 64)
	s.hub[ch] = struct{}{}
	snap := append([]byte("event: state\ndata: "), s.snapshotLocked()...)
	snap = append(snap, '\n', '\n')
	s.mu.Unlock()

	fmt.Fprintf(w, "retry: 1000\n\n")
	w.Write(snap)
	if fl != nil {
		fl.Flush()
	}
	defer func() {
		s.mu.Lock()
		if _, ok := s.hub[ch]; ok {
			delete(s.hub, ch)
			close(ch)
		}
		s.mu.Unlock()
	}()
	for {
		select {
		case <-r.Context().Done():
			return
		case msg, ok := <-ch:
			if !ok {
				return
			}
			if _, err := w.Write(msg); err != nil {
				return
			}
			if fl != nil {
				fl.Flush()
			}
		}
	}
}

func (s *server) handleState(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	b := s.snapshotLocked()
	s.mu.Unlock()
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Write(b)
}

func (s *server) handleCommand(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, errObj("method_not_allowed"))
		return
	}
	if !s.gate(w) {
		return
	}
	var cmd Command
	if err := json.NewDecoder(r.Body).Decode(&cmd); err != nil || cmd.ActionID == "" {
		writeJSON(w, http.StatusBadRequest, errObj("bad_request"))
		return
	}
	s.mu.Lock()
	out, err := s.core.Submit(cmd)
	if err == nil {
		s.saveLocked()
		s.broadcastLocked()
	}
	rev := s.core.Revision
	expected := s.core.Projected()
	s.mu.Unlock()
	switch err {
	case nil:
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "command": out})
	case ErrDuplicate:
		// 断线重连后的重发：幂等成功，不多翻一页。
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "duplicate": true})
	case ErrStaleRevision:
		writeJSON(w, http.StatusConflict, map[string]any{"error": "stale_revision", "revision": rev})
	case ErrFromMismatch:
		writeJSON(w, http.StatusConflict, map[string]any{"error": "from_mismatch", "expected_from": expected})
	case ErrNoTarget:
		writeJSON(w, http.StatusBadRequest, errObj("no_target"))
	default:
		writeJSON(w, http.StatusInternalServerError, errObj(err.Error()))
	}
}

func (s *server) handleAck(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, errObj("method_not_allowed"))
		return
	}
	if !s.gate(w) {
		return
	}
	var in struct {
		ActionID string `json:"action_id"`
	}
	if err := json.NewDecoder(r.Body).Decode(&in); err != nil || in.ActionID == "" {
		writeJSON(w, http.StatusBadRequest, errObj("bad_request"))
		return
	}
	s.mu.Lock()
	done, err := s.core.Ack(in.ActionID)
	if err == nil {
		s.saveLocked()
		s.broadcastLocked()
	}
	s.mu.Unlock()
	if err != nil {
		writeJSON(w, http.StatusConflict, errObj("not_head"))
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "command": done})
}

func (s *server) handleDeck(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, errObj("method_not_allowed"))
		return
	}
	var in struct {
		Slides []string `json:"slides"`
	}
	if err := json.NewDecoder(r.Body).Decode(&in); err != nil {
		writeJSON(w, http.StatusBadRequest, errObj("bad_request"))
		return
	}
	for _, id := range in.Slides {
		if !slideID.MatchString(id) {
			writeJSON(w, http.StatusBadRequest, errObj("bad_slide_id"))
			return
		}
	}
	s.mu.Lock()
	s.core.ChangeDeck(in.Slides)
	rev := s.core.Revision
	s.saveLocked()
	s.broadcastLocked()
	s.mu.Unlock()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "revision": rev})
}

func (s *server) handleDecks(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"decks": s.decks})
}

func (s *server) handleSettings(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, errObj("method_not_allowed"))
		return
	}
	var in struct {
		NetworkUp  bool `json:"network_up"`
		AutoAck    bool `json:"auto_ack"`
		AckDelayMs int  `json:"ack_delay_ms"`
	}
	if err := json.NewDecoder(r.Body).Decode(&in); err != nil {
		writeJSON(w, http.StatusBadRequest, errObj("bad_request"))
		return
	}
	if in.AckDelayMs < 0 {
		in.AckDelayMs = 0
	}
	s.mu.Lock()
	wasUp := s.core.NetworkUp
	s.core.NetworkUp = in.NetworkUp
	s.core.AutoAck = in.AutoAck
	s.core.AckDelayMs = in.AckDelayMs
	if wasUp && !in.NetworkUp {
		// 断线：关闭所有 SSE 连接，客户端进入自动重连。
		for ch := range s.hub {
			delete(s.hub, ch)
			close(ch)
		}
	}
	s.saveLocked()
	s.broadcastLocked()
	s.mu.Unlock()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

// handleNote 按稳定页 ID 返回备注；只有遥控端页面会调用它。
func (s *server) handleNote(w http.ResponseWriter, r *http.Request) {
	if !s.gate(w) {
		return
	}
	page := r.URL.Query().Get("page")
	note, ok := s.notes[page]
	if !ok {
		writeJSON(w, http.StatusNotFound, errObj("no_note"))
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"page": page, "note": note})
}
