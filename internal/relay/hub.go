// Package relay implements the in-the-middle Go service: an SSE fan-out hub
// and the controllable packet queue that can hold, drop and release structural
// increments in arbitrary order.
package relay

import (
	"sync"
)

// SSEEvent is one named Server-Sent Event carrying already-encoded JSON data.
type SSEEvent struct {
	Name string
	Data []byte
}

// Subscriber is one open SSE connection for a role.
type Subscriber struct {
	Role string
	Ch   chan SSEEvent

	mu     sync.RWMutex
	closed bool
}

// Send delivers an event without blocking. A full channel drops the event;
// local sim traffic is tiny and buffers are generous.
func (s *Subscriber) Send(ev SSEEvent) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if s.closed {
		return
	}
	select {
	case s.Ch <- ev:
	default:
		// Slow consumer: drop rather than stall the relay.
	}
}

// Close marks the subscriber closed and closes its channel exactly once.
func (s *Subscriber) Close() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.closed {
		s.closed = true
		close(s.Ch)
	}
}

// Hub fans frames out to SSE subscribers grouped by role.
type Hub struct {
	mu     sync.RWMutex
	nextID uint64
	subs   map[string]map[uint64]*Subscriber

	// OnPresence, when set, is called after subscribe/unsubscribe with the
	// current role->connection count.
	OnPresence func(counts map[string]int)
}

func NewHub() *Hub {
	return &Hub{subs: make(map[string]map[uint64]*Subscriber)}
}

// Subscribe registers a new subscriber for role with the given buffer size.
func (h *Hub) Subscribe(role string, buffer int) *Subscriber {
	h.mu.Lock()
	h.nextID++
	id := h.nextID
	s := &Subscriber{Role: role, Ch: make(chan SSEEvent, buffer)}
	if h.subs[role] == nil {
		h.subs[role] = make(map[uint64]*Subscriber)
	}
	h.subs[role][id] = s
	counts := h.presenceLocked()
	h.mu.Unlock()
	if h.OnPresence != nil {
		h.OnPresence(counts)
	}
	return s
}

// Unsubscribe removes and closes a subscriber.
func (h *Hub) Unsubscribe(s *Subscriber) {
	if s == nil {
		return
	}
	h.mu.Lock()
	if m, ok := h.subs[s.Role]; ok {
		for id, sub := range m {
			if sub == s {
				delete(m, id)
				break
			}
		}
		if len(m) == 0 {
			delete(h.subs, s.Role)
		}
	}
	counts := h.presenceLocked()
	h.mu.Unlock()
	s.Close()
	if h.OnPresence != nil {
		h.OnPresence(counts)
	}
}

func (h *Hub) presenceLocked() map[string]int {
	out := make(map[string]int, len(h.subs))
	for role, m := range h.subs {
		out[role] = len(m)
	}
	return out
}

// Presence returns current role -> subscriber count.
func (h *Hub) Presence() map[string]int {
	h.mu.RLock()
	defer h.mu.RUnlock()
	return h.presenceLocked()
}

// SendToRole delivers an event to every subscriber of one role.
func (h *Hub) SendToRole(role string, ev SSEEvent) {
	h.mu.RLock()
	subs := make([]*Subscriber, 0, len(h.subs[role]))
	for _, s := range h.subs[role] {
		subs = append(subs, s)
	}
	h.mu.RUnlock()
	for _, s := range subs {
		s.Send(ev)
	}
}

// Broadcast delivers an event to every subscriber of every role.
func (h *Hub) Broadcast(ev SSEEvent) {
	h.mu.RLock()
	var all []*Subscriber
	for _, m := range h.subs {
		for _, s := range m {
			all = append(all, s)
		}
	}
	h.mu.RUnlock()
	for _, s := range all {
		s.Send(ev)
	}
}

// RoleCount is a convenience for /api/status.
func (h *Hub) RoleCount(role string) int {
	h.mu.RLock()
	defer h.mu.RUnlock()
	return len(h.subs[role])
}
