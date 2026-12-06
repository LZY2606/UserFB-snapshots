// Package server wires the relay hub, chaos queue and static web assets into
// one local HTTP service.
package server

import (
	"encoding/json"
	"fmt"
	"io"
	"io/fs"
	"log"
	"mime"
	"net/http"
	"strings"
	"sync"
	"time"

	"menusim/internal/protocol"
	"menusim/internal/relay"
)

// FrameRecord is one observed frame in the recent-history ring.
type FrameRecord struct {
	At    time.Time       `json:"at"`
	Frame json.RawMessage `json:"frame"`
}

// FrameRing keeps the last N posted frames for the inspector / status.
type FrameRing struct {
	mu     sync.Mutex
	frames []FrameRecord
	cap    int
}

func NewFrameRing(cap int) *FrameRing { return &FrameRing{cap: cap} }

func (r *FrameRing) Add(raw []byte) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.frames = append(r.frames, FrameRecord{At: time.Now(), Frame: append(json.RawMessage(nil), raw...)})
	if len(r.frames) > r.cap {
		r.frames = r.frames[len(r.frames)-r.cap:]
	}
}

func (r *FrameRing) List(limit int) []FrameRecord {
	r.mu.Lock()
	defer r.mu.Unlock()
	if limit <= 0 || limit > len(r.frames) {
		limit = len(r.frames)
	}
	out := make([]FrameRecord, limit)
	copy(out, r.frames[len(r.frames)-limit:])
	return out
}

func (r *FrameRing) Clear() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.frames = nil
}

// Server holds the shared dependencies.
type Server struct {
	Hub   *relay.Hub
	Queue *relay.Queue
	Ring  *FrameRing
	mux   *http.ServeMux
	web   fs.FS
}

// New builds the server and registers routes. web is the embedded `web`
// subtree containing index.html, *.html and assets/.
func New(web fs.FS) *Server {
	s := &Server{
		Hub:   relay.NewHub(),
		Queue: relay.NewQueue(),
		Ring:  NewFrameRing(200),
		web:   web,
	}
	s.Queue.Deliver = func(raw []byte) {
		s.Hub.SendToRole(protocol.RoleMenu, relay.SSEEvent{Name: "frame", Data: raw})
	}
	s.Queue.OnChange = func() {
		b, err := json.Marshal(s.Queue.Snapshot())
		if err == nil {
			s.Hub.SendToRole(protocol.RoleControl, relay.SSEEvent{Name: "queue", Data: b})
		}
	}
	s.Hub.OnPresence = func(counts map[string]int) {
		b, err := json.Marshal(map[string]any{"presence": counts, "ts": time.Now().UnixMilli()})
		if err == nil {
			s.Hub.SendToRole(protocol.RoleControl, relay.SSEEvent{Name: "presence", Data: b})
		}
	}

	// Make sure ES modules are served with a JavaScript MIME type on every OS.
	_ = mime.AddExtensionType(".js", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".mjs", "text/javascript; charset=utf-8")
	_ = mime.AddExtensionType(".css", "text/css; charset=utf-8")
	_ = mime.AddExtensionType(".html", "text/html; charset=utf-8")
	_ = mime.AddExtensionType(".json", "application/json; charset=utf-8")
	_ = mime.AddExtensionType(".svg", "image/svg+xml")

	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/status", s.handleStatus)
	mux.HandleFunc("GET /api/queue", s.handleQueueGet)
	mux.HandleFunc("POST /api/queue/auto", s.handleQueueAuto)
	mux.HandleFunc("POST /api/queue/release-all", s.handleQueueReleaseAll)
	mux.HandleFunc("POST /api/queue/{qid}/release", s.handleQueueReleaseOne)
	mux.HandleFunc("POST /api/queue/{qid}/drop", s.handleQueueDrop)
	mux.HandleFunc("POST /api/session/reset", s.handleReset)
	mux.HandleFunc("GET /api/frames", s.handleFrames)
	mux.HandleFunc("POST /api/frame", s.handleFrame)
	mux.HandleFunc("GET /events", s.handleEvents)
	mux.Handle("GET /", http.FileServer(http.FS(web)))
	s.mux = mux
	return s
}

// Handler returns the root HTTP handler.
func (s *Server) Handler() http.Handler { return s.mux }

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeSSE(w http.ResponseWriter, name string, data []byte) error {
	// SSE data frames must not contain raw newlines inside the data payload;
	// all our payloads are compact single-line JSON.
	if strings.ContainsAny(string(data), "\n\r") {
		var buf strings.Builder
		for _, line := range strings.Split(string(data), "\n") {
			fmt.Fprintf(&buf, "data: %s\n", line)
		}
		_, err := fmt.Fprintf(w, "event: %s\n%s\n", name, buf.String())
		return err
	}
	_, err := fmt.Fprintf(w, "event: %s\ndata: %s\n\n", name, data)
	return err
}

func (s *Server) handleStatus(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":       true,
		"ts":       time.Now().UnixMilli(),
		"presence": s.Hub.Presence(),
		"queue":    s.Queue.Snapshot(),
		"frames":   len(s.Ring.List(0)),
		"service":  "menusim-relay",
	})
}

func (s *Server) handleQueueGet(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, s.Queue.Snapshot())
}

func (s *Server) handleQueueAuto(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Auto bool `json:"auto"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<16)).Decode(&body); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	snap := s.Queue.SetAuto(body.Auto)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "queue": snap})
}

func (s *Server) handleQueueReleaseAll(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Order string `json:"order"`
	}
	_ = json.NewDecoder(io.LimitReader(r.Body, 1<<16)).Decode(&body)
	switch body.Order {
	case relay.OrderReverse, relay.OrderShuffle, relay.OrderArrival:
	default:
		body.Order = relay.OrderArrival
	}
	released := s.Queue.ReleaseAll(body.Order)
	ids := make([]string, 0, len(released))
	for _, p := range released {
		ids = append(ids, p.QID)
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "order": body.Order, "released": ids})
}

func (s *Server) handleQueueReleaseOne(w http.ResponseWriter, r *http.Request) {
	qid := r.PathValue("qid")
	p, ok := s.Queue.Release(qid)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]any{"ok": false, "error": "packet not pending: " + qid})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "packet": p})
}

func (s *Server) handleQueueDrop(w http.ResponseWriter, r *http.Request) {
	qid := r.PathValue("qid")
	p, ok := s.Queue.Drop(qid)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]any{"ok": false, "error": "packet not pending: " + qid})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "packet": p})
}

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	s.Queue.Reset()
	s.Ring.Clear()
	b, _ := json.Marshal(map[string]any{"ts": time.Now().UnixMilli(), "reason": "session-reset"})
	s.Hub.Broadcast(relay.SSEEvent{Name: "reset", Data: b})
	// Queue.Reset already emitted a queue snapshot to control.
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleFrames(w http.ResponseWriter, r *http.Request) {
	limit := 100
	writeJSON(w, http.StatusOK, map[string]any{"frames": s.Ring.List(limit)})
}

// handleFrame is the single ingress for all browser-to-relay frames.
func (s *Server) handleFrame(w http.ResponseWriter, r *http.Request) {
	body, err := io.ReadAll(io.LimitReader(r.Body, 2<<20))
	if err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	if len(strings.TrimSpace(string(body))) == 0 {
		writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "empty frame"})
		return
	}
	var meta protocol.Meta
	if err := json.Unmarshal(body, &meta); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "invalid JSON: " + err.Error()})
		return
	}

	s.Ring.Add(body)

	// Every frame is mirrored to the control console as an observer event.
	var decoded any
	if err := json.Unmarshal(body, &decoded); err == nil {
		mb, _ := json.Marshal(map[string]any{"frame": decoded})
		s.Hub.SendToRole(protocol.RoleControl, relay.SSEEvent{Name: "mirror", Data: mb})
	}

	// Versioned structure from the document goes through the chaos queue.
	if meta.IsStructurePacket() {
		p := s.Queue.Enqueue(body, meta)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "qid": p.QID, "state": p.State})
		return
	}

	// Everything else is delivered immediately by its `to` role.
	switch meta.To {
	case protocol.RoleDocument, protocol.RoleMenu:
		s.Hub.SendToRole(meta.To, relay.SSEEvent{Name: "frame", Data: body})
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "routed": meta.To, "type": meta.Type})
}

// handleEvents is the SSE stream for one role.
func (s *Server) handleEvents(w http.ResponseWriter, r *http.Request) {
	role := r.URL.Query().Get("role")
	if role != protocol.RoleDocument && role != protocol.RoleMenu && role != protocol.RoleControl {
		http.Error(w, "role must be document|menu|control", http.StatusBadRequest)
		return
	}
	flusher, ok := w.(http.Flusher)
	if !ok {
		http.Error(w, "streaming unsupported", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache, no-transform")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")
	w.WriteHeader(http.StatusOK)

	sub := s.Hub.Subscribe(role, 256)
	defer s.Hub.Unsubscribe(sub)

	hello, _ := json.Marshal(map[string]any{"role": role, "ts": time.Now().UnixMilli()})
	if err := writeSSE(w, "hello", hello); err != nil {
		return
	}
	flusher.Flush()

	ctx := r.Context()
	for {
		select {
		case <-ctx.Done():
			return
		case ev, open := <-sub.Ch:
			if !open {
				return
			}
			if err := writeSSE(w, ev.Name, ev.Data); err != nil {
				log.Printf("sse write role=%s: %v", role, err)
				return
			}
			flusher.Flush()
		}
	}
}
