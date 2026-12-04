package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"flag"
	"io"
	"log"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"

	"stagecue/internal/stage"
)

type server struct {
	engine *stage.Engine
	root   string
}

type apiResponse struct {
	OK       bool            `json:"ok"`
	Error    *apiError       `json:"error,omitempty"`
	Session  *stage.Session  `json:"session,omitempty"`
	Snapshot *stage.Snapshot `json:"snapshot,omitempty"`
	Receipt  *stage.Receipt  `json:"receipt,omitempty"`
}

type apiError struct {
	Code    string `json:"code"`
	Message string `json:"message"`
}

func (s *server) writeJSON(w http.ResponseWriter, status int, payload apiResponse) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	if err := json.NewEncoder(w).Encode(payload); err != nil {
		log.Printf("encode response: %v", err)
	}
}

func (s *server) fail(w http.ResponseWriter, err error) {
	var oe *stage.Error
	if !errors.As(err, &oe) || oe == nil {
		oe = &stage.Error{Status: 500, Code: "internal", Message: "服务器内部错误"}
	}
	s.writeJSON(w, oe.Status, apiResponse{OK: false, Error: &apiError{Code: oe.Code, Message: oe.Message}})
}

func tokenOf(r *http.Request) string {
	return r.Header.Get("X-Stage-Token")
}

func decode(w http.ResponseWriter, r *http.Request, dst any) error {
	dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return &stage.Error{Status: 400, Code: "invalid_json", Message: "请求内容不是合法的 JSON"}
	}
	return nil
}

func (s *server) handleJoin(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Operator string `json:"operator"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	session, snap, err := s.engine.Join(body.Operator)
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Session: &session, Snapshot: &snap})
}

func (s *server) handleTakeover(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Operator string `json:"operator"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	session, snap, err := s.engine.Takeover(body.Operator)
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Session: &session, Snapshot: &snap})
}

func (s *server) handleRelease(w http.ResponseWriter, r *http.Request) {
	snap, err := s.engine.Release(tokenOf(r))
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap})
}

func (s *server) handleState(w http.ResponseWriter, r *http.Request) {
	session, snap := s.engine.Session(tokenOf(r))
	s.writeJSON(w, 200, apiResponse{OK: true, Session: &session, Snapshot: &snap})
}

func (s *server) handleStandby(w http.ResponseWriter, r *http.Request) {
	var body struct {
		CueID    string `json:"cue_id"`
		Revision int    `json:"revision"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	snap, err := s.engine.Standby(tokenOf(r), body.CueID, body.Revision)
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap})
}

func (s *server) handleGo(w http.ResponseWriter, r *http.Request) {
	var body struct {
		CueID string `json:"cue_id"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	snap, receipt, err := s.engine.Go(tokenOf(r), body.CueID)
	if err != nil {
		fresh := s.engine.Snapshot()
		s.writeJSON(w, httpStatusOf(err), apiResponse{OK: false, Error: errorOf(err), Snapshot: &fresh})
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap, Receipt: receipt})
}

func (s *server) handleRetry(w http.ResponseWriter, r *http.Request) {
	var body struct {
		CueID  string `json:"cue_id"`
		Reason string `json:"reason"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	snap, receipt, err := s.engine.Retry(tokenOf(r), body.CueID, body.Reason)
	if err != nil {
		fresh := s.engine.Snapshot()
		s.writeJSON(w, httpStatusOf(err), apiResponse{OK: false, Error: errorOf(err), Snapshot: &fresh})
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap, Receipt: receipt})
}

func (s *server) handleEdit(w http.ResponseWriter, r *http.Request) {
	var body struct {
		CueID string         `json:"cue_id"`
		Patch stage.CuePatch `json:"patch"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	snap, err := s.engine.Edit(tokenOf(r), body.CueID, body.Patch)
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap})
}

func (s *server) handleRehearsal(w http.ResponseWriter, r *http.Request, direction string) {
	var (
		snap stage.Snapshot
		err  *stage.Error
	)
	if direction == "back" {
		snap, err = s.engine.RehearsalBack(tokenOf(r))
	} else {
		snap, err = s.engine.RehearsalForward(tokenOf(r))
	}
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap})
}

func (s *server) handleSimDevice(w http.ResponseWriter, r *http.Request) {
	var body struct {
		NextReply string `json:"next_reply"`
	}
	if err := decode(w, r, &body); err != nil {
		s.fail(w, err)
		return
	}
	snap, err := s.engine.SetSimDevice(tokenOf(r), body.NextReply)
	if err != nil {
		s.fail(w, err)
		return
	}
	s.writeJSON(w, 200, apiResponse{OK: true, Snapshot: &snap})
}

func httpStatusOf(err error) int {
	if err == nil {
		return 200
	}
	var oe *stage.Error
	if errors.As(err, &oe) {
		return oe.Status
	}
	return 500
}

func errorOf(err error) *apiError {
	if err == nil {
		return nil
	}
	var oe *stage.Error
	if errors.As(err, &oe) {
		return &apiError{Code: oe.Code, Message: oe.Message}
	}
	return &apiError{Code: "internal", Message: "服务器内部错误"}
}

func (s *server) route() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/api/join", s.handleJoin)
	mux.HandleFunc("/api/takeover", s.handleTakeover)
	mux.HandleFunc("/api/release", s.handleRelease)
	mux.HandleFunc("/api/state", s.handleState)
	mux.HandleFunc("/api/standby", s.handleStandby)
	mux.HandleFunc("/api/go", s.handleGo)
	mux.HandleFunc("/api/retry", s.handleRetry)
	mux.HandleFunc("/api/edit", s.handleEdit)
	mux.HandleFunc("/api/rehearsal/back", func(w http.ResponseWriter, r *http.Request) { s.handleRehearsal(w, r, "back") })
	mux.HandleFunc("/api/rehearsal/forward", func(w http.ResponseWriter, r *http.Request) { s.handleRehearsal(w, r, "forward") })
	mux.HandleFunc("/api/sim-device", s.handleSimDevice)

	fs := http.FileServer(http.Dir(s.root))
	mux.Handle("/", noCache(fs))
	return mux
}

func noCache(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-store")
		next.ServeHTTP(w, r)
	})
}

func main() {
	addr := flag.String("addr", envOr("STAGE_ADDR", "127.0.0.1:8788"), "listen address, unix socket path, or @abstract")
	root := flag.String("web", envOr("STAGE_WEB", "web"), "directory with static browser app")
	stdio := flag.Bool("stdio", false, "serve HTTP requests as JSON lines on stdin/stdout (no socket)")
	flag.Parse()

	absRoot, err := filepath.Abs(*root)
	if err != nil {
		log.Fatalf("resolve web root: %v", err)
	}
	if _, err := os.Stat(filepath.Join(absRoot, "index.html")); err != nil {
		log.Fatalf("web app not found at %s: %v", absRoot, err)
	}

	srv := &server{engine: stage.NewEngine(), root: absRoot}
	handler := srv.route()
	if *stdio {
		log.Printf("stage prompt app in stdio mode (web root %s)", absRoot)
		runStdio(handler)
		return
	}

	httpSrv := &http.Server{Handler: handler}

	// A path address (or @abstract on Linux) selects a unix socket. This is the
	// transport used by automated checks on hosts that forbid loopback binds.
	var ln net.Listener
	var err2 error
	if strings.HasPrefix(*addr, "@") || strings.Contains(*addr, "/") {
		if !strings.HasPrefix(*addr, "@") {
			_ = os.Remove(*addr)
		}
		ln, err2 = net.Listen("unix", *addr)
	} else {
		ln, err2 = net.Listen("tcp", *addr)
	}
	if err2 != nil {
		log.Fatalf("listen on %s: %v", *addr, err2)
	}
	log.Printf("stage prompt app listening on %s (web root %s)", ln.Addr(), absRoot)
	if err := httpSrv.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}

func envOr(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

// stdioRequest is one JSON line on stdin when the service runs with -stdio.
// It targets the same mux as the browser, so checks exercise the real routing
// and engine even on hosts where no socket may be bound.
type stdioRequest struct {
	ID     int             `json:"id"`
	Method string          `json:"method"`
	Path   string          `json:"path"`
	Token  string          `json:"token"`
	Body   json.RawMessage `json:"body"`
}

type stdioResponse struct {
	ID      int             `json:"id"`
	Status  int             `json:"status"`
	Payload json.RawMessage `json:"payload,omitempty"`
}

func runStdio(handler http.Handler) {
	in := bufio.NewScanner(os.Stdin)
	in.Buffer(make([]byte, 0, 64*1024), 4<<20)
	out := json.NewEncoder(os.Stdout)
	for in.Scan() {
		line := strings.TrimSpace(in.Text())
		if line == "" {
			continue
		}
		var req stdioRequest
		if err := json.Unmarshal([]byte(line), &req); err != nil {
			_ = out.Encode(stdioResponse{ID: req.ID, Status: 400, Payload: mustJSON(apiResponse{
				OK: false, Error: &apiError{Code: "invalid_json", Message: "请求内容不是合法的 JSON"},
			})})
			continue
		}
		var body io.Reader = http.NoBody
		if len(req.Body) > 0 {
			body = bytes.NewReader(req.Body)
		}
		httpReq := httptest.NewRequest(req.Method, req.Path, body)
		if req.Token != "" {
			httpReq.Header.Set("X-Stage-Token", req.Token)
		}
		rec := httptest.NewRecorder()
		handler.ServeHTTP(rec, httpReq)
		_ = out.Encode(stdioResponse{ID: req.ID, Status: rec.Code, Payload: json.RawMessage(rec.Body.Bytes())})
	}
}

func mustJSON(v any) json.RawMessage {
	b, _ := json.Marshal(v)
	return b
}
