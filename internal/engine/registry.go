package engine

import (
	"fmt"
	"sync"
)

// Registry holds one virtual network per session id. Sessions never share a
// clock, queue or request history.
type Registry struct {
	mu       sync.Mutex
	sessions map[string]*Session
	order    []string
}

func NewRegistry() *Registry {
	return &Registry{sessions: make(map[string]*Session)}
}

// Get returns the existing session or creates a fresh one.
func (r *Registry) Get(id string) (*Session, error) {
	if id == "" {
		return nil, fmt.Errorf("session id must not be empty")
	}
	if len(id) > 128 {
		return nil, fmt.Errorf("session id is too long")
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if s, ok := r.sessions[id]; ok {
		return s, nil
	}
	s := NewSession(id)
	r.sessions[id] = s
	r.order = append(r.order, id)
	return s, nil
}

// List returns the known session ids in creation order.
func (r *Registry) List() []string {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]string, len(r.order))
	copy(out, r.order)
	return out
}
