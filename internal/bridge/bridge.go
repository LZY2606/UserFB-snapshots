// Package bridge is the middle relay of the dual-face menu simulator.
//
// It is deliberately semantics-free: it never validates menu versions or
// action ids. Its only job is to carry JSON envelopes between the document
// face and the native-menu face, and to give the operator a scriptable gate
// per lane so incremental packets can be held, released in an arbitrary
// order, dropped (simulated loss), or cleared. Every forwarded envelope is
// also fanned out to SSE subscribers and appended to a ring log so the
// browser console and the Node checks can observe the exact release order.
package bridge

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"sync"
	"time"
)

const (
	// LaneDown carries document-face -> menu-face packets:
	// snapshot / delta / availability.
	LaneDown = "down"
	// LaneUp carries menu-face -> document-face envelopes:
	// click / snapshot-request.
	LaneUp = "up"

	StatusQueued   = "queued"
	StatusReleased = "released"
	StatusDropped  = "dropped"
	StatusCleared  = "cleared"

	ModePass = "pass"
	ModeHold = "hold"
)

// ErrNotFound is returned when a queue item id does not exist.
var ErrNotFound = errors.New("queue item not found")

// Item is one envelope sitting in (or passing through) a lane gate.
type Item struct {
	ID         string          `json:"id"`
	Lane       string          `json:"lane"`
	EnqSeq     int64           `json:"enqSeq"`
	BridgeSeq  int64           `json:"bridgeSeq"`
	Kind       string          `json:"kind,omitempty"`
	DocID      string          `json:"docId,omitempty"`
	ActionID   string          `json:"actionId,omitempty"`
	BindingEp  int64           `json:"bindingEpoch,omitempty"`
	Version    int             `json:"version,omitempty"`
	Base       int             `json:"base,omitempty"`
	Next       int             `json:"next,omitempty"`
	HaveVersion int            `json:"haveVersion,omitempty"`
	Status     string          `json:"status"`
	ReceivedAt int64           `json:"receivedAt"`
	ReleasedAt int64           `json:"releasedAt,omitempty"`
	Raw        json.RawMessage `json:"-"`
}

// Wrapper is the SSE / event-log payload for a forwarded envelope.
type Wrapper struct {
	Lane       string          `json:"lane"`
	BridgeSeq  int64           `json:"bridgeSeq"`
	EnqSeq     int64           `json:"enqSeq"`
	ReceivedAt int64           `json:"receivedAt"`
	ReleasedAt int64           `json:"releasedAt,omitempty"`
	Envelope   json.RawMessage `json:"envelope"`
}

// Event is one entry in the bridge ring log.
type Event struct {
	Seq    int64  `json:"seq"`
	At     int64  `json:"at"`
	Type   string `json:"type"` // ingest | forward | release | drop | clear | mode | reset
	Lane   string `json:"lane,omitempty"`
	ItemID string `json:"itemId,omitempty"`
	Mode   string `json:"mode,omitempty"`
	Data   any    `json:"data,omitempty"`
}

// Hub fans framed JSON payloads out to SSE subscribers.
type Hub struct {
	mu   sync.Mutex
	subs map[chan []byte]struct{}
}

// NewHub creates an empty Hub.
func NewHub() *Hub { return &Hub{subs: make(map[chan []byte]struct{})} }

// Subscribe returns a buffered channel that receives broadcast payloads.
func (h *Hub) Subscribe() chan []byte {
	ch := make(chan []byte, 256)
	h.mu.Lock()
	h.subs[ch] = struct{}{}
	h.mu.Unlock()
	return ch
}

// Unsubscribe removes and closes a subscriber channel.
func (h *Hub) Unsubscribe(ch chan []byte) {
	h.mu.Lock()
	if _, ok := h.subs[ch]; ok {
		delete(h.subs, ch)
		close(ch)
	}
	h.mu.Unlock()
}

// Broadcast sends a payload to every subscriber; a full channel is skipped
// so one slow browser tab cannot stall the relay.
func (h *Hub) Broadcast(b []byte) {
	h.mu.Lock()
	defer h.mu.Unlock()
	for ch := range h.subs {
		select {
		case ch <- b:
		default:
		}
	}
}

// LaneQueue is the scriptable gate for one direction.
type LaneQueue struct {
	mu      sync.Mutex
	name    string
	mode    string
	pending []*Item
	history []*Item
	enqSeq  int64
}

func newLane(name string) *LaneQueue {
	return &LaneQueue{name: name, mode: ModePass}
}

// Mode returns the current gate mode.
func (q *LaneQueue) Mode() string {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.mode
}

// SetMode changes the gate mode.
func (q *LaneQueue) SetMode(mode string) {
	q.mu.Lock()
	q.mode = mode
	q.mu.Unlock()
}

func (q *LaneQueue) enqueue(item *Item) {
	q.mu.Lock()
	q.enqSeq++
	item.EnqSeq = q.enqSeq
	q.pending = append(q.pending, item)
	q.mu.Unlock()
}

func (q *LaneQueue) finish(item *Item, status string) {
	q.mu.Lock()
	item.Status = status
	if status == StatusReleased {
		item.ReleasedAt = time.Now().UnixMilli()
	}
	q.history = append(q.history, item)
	if len(q.history) > 200 {
		q.history = q.history[len(q.history)-200:]
	}
	q.mu.Unlock()
}

func (q *LaneQueue) take(id string) (*Item, int, error) {
	q.mu.Lock()
	defer q.mu.Unlock()
	for i, it := range q.pending {
		if it.ID == id {
			q.pending = append(q.pending[:i], q.pending[i+1:]...)
			return it, i, nil
		}
	}
	return nil, -1, ErrNotFound
}

// ReleaseAll removes every pending item in enqueue order and returns them.
func (q *LaneQueue) ReleaseAll() []*Item {
	q.mu.Lock()
	items := q.pending
	q.pending = nil
	for _, it := range items {
		it.Status = StatusReleased
		it.ReleasedAt = time.Now().UnixMilli()
		q.history = append(q.history, it)
	}
	if len(q.history) > 200 {
		q.history = q.history[len(q.history)-200:]
	}
	q.mu.Unlock()
	return items
}

// Clear discards all pending items without forwarding them.
func (q *LaneQueue) Clear() []*Item {
	q.mu.Lock()
	items := q.pending
	q.pending = nil
	for _, it := range items {
		it.Status = StatusCleared
		q.history = append(q.history, it)
	}
	q.mu.Unlock()
	return items
}

func (q *LaneQueue) snapshot() map[string]any {
	q.mu.Lock()
	defer q.mu.Unlock()
	pending := make([]*Item, len(q.pending))
	copy(pending, q.pending)
	hist := make([]*Item, len(q.history))
	copy(hist, q.history)
	return map[string]any{
		"lane":    q.name,
		"mode":    q.mode,
		"pending": pending,
		"history": hist,
	}
}

// Server wires the two lanes, the hub and the ring log together.
type Server struct {
	Hub   *Hub
	Down  *LaneQueue
	Up    *LaneQueue
	mu    sync.Mutex
	seq   int64
	ring  []Event
}

// New creates a relay server with both lanes in pass mode.
func New() *Server {
	return &Server{
		Hub:  NewHub(),
		Down: newLane(LaneDown),
		Up:   newLane(LaneUp),
	}
}

func (s *Server) lane(name string) (*LaneQueue, error) {
	switch name {
	case LaneDown:
		return s.Down, nil
	case LaneUp:
		return s.Up, nil
	default:
		return nil, fmt.Errorf("unknown lane %q", name)
	}
}

func (s *Server) record(ev Event) Event {
	s.mu.Lock()
	s.seq++
	ev.Seq = s.seq
	if ev.At == 0 {
		ev.At = time.Now().UnixMilli()
	}
	s.ring = append(s.ring, ev)
	if len(s.ring) > 400 {
		s.ring = s.ring[len(s.ring)-400:]
	}
	s.mu.Unlock()
	return ev
}

// Log returns ring events with seq strictly greater than since.
func (s *Server) Log(since int64) []Event {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Event, 0, len(s.ring))
	for _, ev := range s.ring {
		if ev.Seq > since {
			out = append(out, ev)
		}
	}
	return out
}

func envelopePreview(raw json.RawMessage) (kind, docID, actionID string, epoch int64, version, base, next, haveVersion int, id string) {
	var p struct {
		ID           string `json:"id"`
		Kind         string `json:"kind"`
		DocID        string `json:"docId"`
		ActionID     string `json:"actionId"`
		BindingEpoch int64  `json:"bindingEpoch"`
		Version      int    `json:"version"`
		Base         int    `json:"base"`
		Next         int    `json:"next"`
		HaveVersion  int    `json:"haveVersion"`
	}
	if err := json.Unmarshal(raw, &p); err != nil {
		return
	}
	return p.Kind, p.DocID, p.ActionID, p.BindingEpoch, p.Version, p.Base, p.Next, p.HaveVersion, p.ID
}

func (s *Server) makeItem(lane string, raw []byte) (*Item, error) {
	var probe map[string]json.RawMessage
	if err := json.Unmarshal(raw, &probe); err != nil {
		return nil, fmt.Errorf("body is not a JSON envelope: %w", err)
	}
	kind, docID, actionID, epoch, version, base, next, haveVersion, id := envelopePreview(raw)
	if id == "" {
		id = fmt.Sprintf("%s_%d", lane, time.Now().UnixNano())
	}
	s.mu.Lock()
	s.seq++
	bseq := s.seq
	s.mu.Unlock()
	return &Item{
		ID:          id,
		Lane:        lane,
		BridgeSeq:   bseq,
		Kind:        kind,
		DocID:       docID,
		ActionID:    actionID,
		BindingEp:   epoch,
		Version:     version,
		Base:        base,
		Next:        next,
		HaveVersion: haveVersion,
		Status:      StatusQueued,
		ReceivedAt:  time.Now().UnixMilli(),
		Raw:         append(json.RawMessage(nil), raw...),
	}, nil
}

func (s *Server) wrap(it *Item, releasedAt int64) Wrapper {
	return Wrapper{
		Lane:       it.Lane,
		BridgeSeq:  it.BridgeSeq,
		EnqSeq:     it.EnqSeq,
		ReceivedAt: it.ReceivedAt,
		ReleasedAt: releasedAt,
		Envelope:   it.Raw,
	}
}

func (s *Server) forward(it *Item) {
	w := s.wrap(it, it.ReleasedAt)
	payload, err := json.Marshal(w)
	if err != nil {
		return
	}
	s.record(Event{Type: "forward", Lane: it.Lane, ItemID: it.ID, Data: w})
	s.Hub.Broadcast(payload)
}

// Ingest accepts one raw envelope on the named lane. In pass mode it is
// forwarded immediately; in hold mode it joins the pending queue.
func (s *Server) Ingest(lane string, raw []byte) (*Item, error) {
	q, err := s.lane(lane)
	if err != nil {
		return nil, err
	}
	it, err := s.makeItem(lane, raw)
	if err != nil {
		return nil, err
	}
	if q.Mode() == ModePass {
		q.finish(it, StatusReleased)
		s.forward(it)
		return it, nil
	}
	q.enqueue(it)
	s.record(Event{Type: "ingest", Lane: lane, ItemID: it.ID})
	return it, nil
}

// Release forwards one pending item by id (the operator chooses the order).
func (s *Server) Release(lane, id string) (*Item, error) {
	q, err := s.lane(lane)
	if err != nil {
		return nil, err
	}
	it, _, err := q.take(id)
	if err != nil {
		return nil, err
	}
	q.finish(it, StatusReleased)
	s.record(Event{Type: "release", Lane: lane, ItemID: it.ID})
	s.forward(it)
	return it, nil
}

// ReleaseAll forwards every pending item in enqueue order.
func (s *Server) ReleaseAll(lane string) ([]*Item, error) {
	q, err := s.lane(lane)
	if err != nil {
		return nil, err
	}
	items := q.ReleaseAll()
	for _, it := range items {
		s.record(Event{Type: "release", Lane: lane, ItemID: it.ID})
		s.forward(it)
	}
	return items, nil
}

// Drop discards one pending item (simulated packet loss).
func (s *Server) Drop(lane, id string) (*Item, error) {
	q, err := s.lane(lane)
	if err != nil {
		return nil, err
	}
	it, _, err := q.take(id)
	if err != nil {
		return nil, err
	}
	q.finish(it, StatusDropped)
	s.record(Event{Type: "drop", Lane: lane, ItemID: it.ID})
	return it, nil
}

// Clear discards all pending items on a lane.
func (s *Server) Clear(lane string) ([]*Item, error) {
	q, err := s.lane(lane)
	if err != nil {
		return nil, err
	}
	items := q.Clear()
	s.record(Event{Type: "clear", Lane: lane})
	return items, nil
}

// SetMode switches a lane between pass and hold.
func (s *Server) SetMode(lane, mode string) error {
	q, err := s.lane(lane)
	if err != nil {
		return err
	}
	if mode != ModePass && mode != ModeHold {
		return fmt.Errorf("mode must be %q or %q", ModePass, ModeHold)
	}
	q.SetMode(mode)
	s.record(Event{Type: "mode", Lane: lane, Mode: mode})
	return nil
}

// Reset restores both lanes to pass mode and empties their queues/history.
func (s *Server) Reset() {
	s.Down.SetMode(ModePass)
	s.Up.SetMode(ModePass)
	s.Down.Clear()
	s.Up.Clear()
	s.mu.Lock()
	s.ring = nil
	s.mu.Unlock()
	s.record(Event{Type: "reset"})
}

// State is the JSON snapshot consumed by the chaos console and checks.
func (s *Server) State() map[string]any {
	s.mu.Lock()
	seq := s.seq
	s.mu.Unlock()
	return map[string]any{
		"ok":    true,
		"seq":   seq,
		"lanes": map[string]any{
			LaneDown: s.Down.snapshot(),
			LaneUp:   s.Up.snapshot(),
		},
		"events": s.Log(0),
	}
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

// Routes builds the API mux. The caller adds the static file handler.
func (s *Server) Routes() *http.ServeMux {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "menubridge", "at": time.Now().UnixMilli()})
	})

	ingest := func(lane string) http.HandlerFunc {
		return func(w http.ResponseWriter, r *http.Request) {
			raw, err := readBody(r)
			if err != nil {
				writeError(w, http.StatusBadRequest, err.Error())
				return
			}
			it, err := s.Ingest(lane, raw)
			if err != nil {
				writeError(w, http.StatusBadRequest, err.Error())
				return
			}
			writeJSON(w, http.StatusAccepted, map[string]any{"ok": true, "item": it})
		}
	}
	mux.HandleFunc("POST /api/ingest/down", ingest(LaneDown))
	mux.HandleFunc("POST /api/ingest/up", ingest(LaneUp))

	mux.HandleFunc("GET /api/chaos/state", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, s.State())
	})

	mux.HandleFunc("POST /api/chaos/reset", func(w http.ResponseWriter, r *http.Request) {
		s.Reset()
		writeJSON(w, http.StatusOK, s.State())
	})

	mux.HandleFunc("POST /api/chaos/lane/{lane}/mode", func(w http.ResponseWriter, r *http.Request) {
		lane := r.PathValue("lane")
		var body struct {
			Mode string `json:"mode"`
		}
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			writeError(w, http.StatusBadRequest, "body must be {\"mode\":\"pass|hold\"}")
			return
		}
		if err := s.SetMode(lane, body.Mode); err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeJSON(w, http.StatusOK, s.State())
	})

	mux.HandleFunc("POST /api/chaos/lane/{lane}/release-all", func(w http.ResponseWriter, r *http.Request) {
		items, err := s.ReleaseAll(r.PathValue("lane"))
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "released": items})
	})

	mux.HandleFunc("POST /api/chaos/lane/{lane}/release/{id}", func(w http.ResponseWriter, r *http.Request) {
		it, err := s.Release(r.PathValue("lane"), r.PathValue("id"))
		if errors.Is(err, ErrNotFound) {
			writeError(w, http.StatusNotFound, err.Error())
			return
		}
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "item": it})
	})

	mux.HandleFunc("POST /api/chaos/lane/{lane}/drop/{id}", func(w http.ResponseWriter, r *http.Request) {
		it, err := s.Drop(r.PathValue("lane"), r.PathValue("id"))
		if errors.Is(err, ErrNotFound) {
			writeError(w, http.StatusNotFound, err.Error())
			return
		}
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "item": it})
	})

	mux.HandleFunc("POST /api/chaos/lane/{lane}/clear", func(w http.ResponseWriter, r *http.Request) {
		items, err := s.Clear(r.PathValue("lane"))
		if err != nil {
			writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "cleared": len(items)})
	})

	mux.HandleFunc("GET /api/events/log", func(w http.ResponseWriter, r *http.Request) {
		since := int64(0)
		if q := r.URL.Query().Get("since"); q != "" {
			fmt.Sscan(q, &since)
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "events": s.Log(since)})
	})

	mux.HandleFunc("GET /api/events", s.handleSSE)

	return mux
}

func (s *Server) handleSSE(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache, no-transform")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "streaming unsupported")
		return
	}
	ch := s.Hub.Subscribe()
	defer s.Hub.Unsubscribe(ch)

	fmt.Fprint(w, "event: hello\ndata: {\"ok\":true,\"service\":\"menubridge\"}\n\n")
	flusher.Flush()

	ticker := time.NewTicker(25 * time.Second)
	defer ticker.Stop()
	ctx := r.Context()
	for {
		select {
		case payload, open := <-ch:
			if !open {
				return
			}
			fmt.Fprintf(w, "data: %s\n\n", payload)
			flusher.Flush()
		case <-ticker.C:
			fmt.Fprint(w, ": ping\n\n")
			flusher.Flush()
		case <-ctx.Done():
			return
		}
	}
}

func readBody(r *http.Request) ([]byte, error) {
	defer r.Body.Close()
	// Cap envelopes at 4 MiB; menu snapshots for this simulator are tiny.
	raw, err := io.ReadAll(io.LimitReader(r.Body, 4<<20))
	if err != nil {
		return nil, fmt.Errorf("read envelope body: %w", err)
	}
	if len(raw) == 0 {
		return nil, errors.New("empty body")
	}
	return raw, nil
}
