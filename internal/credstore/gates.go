package credstore

import (
	"errors"
	"sync"
	"time"
)

// Pause points used by the store. They are the only places a state-changing
// request can block, which makes interleavings deterministic for the demo:
//
//	GateReserve   - after request-shape validation, before the serialized
//	                reservation transition (credential lookup and action/
//	                resource authorization happen inside that transition, so
//	                they still precede the reservation itself)
//	GateCommit    - after the operation's simulated work succeeds, before the
//	                atomic commit that consumes the credential and writes the
//	                effect ledger
//
// Holding GateCommit while a second request runs is what proves protection
// lives server-side: the client never disables its own buttons.
const (
	GateReserve = "reserve"
	GateCommit  = "commit"
)

// ErrGateTimeout is returned by a blocked request when it does not get
// released before the deadline. It never mutates store state.
var ErrGateTimeout = errors.New("pause point wait timed out")

type gate struct {
	mu       sync.Mutex
	held     bool
	blocked  int
	released chan struct{}
}

func newGate() *gate {
	g := &gate{}
	g.resetLocked()
	return g
}

// resetLocked creates a fresh release channel; caller must hold g.mu.
func (g *gate) resetLocked() {
	g.released = make(chan struct{})
}

// Gates implements named pause points. When a gate is held every request
// reaching that point blocks until Release (or a timeout). Releasing with no
// waiters only arms the next wait, so a release cannot be "stored" and make a
// later gate hold ineffective.
type Gates struct {
	mu    sync.Mutex
	gates map[string]*gate
}

func NewGates() *Gates {
	return &Gates{gates: map[string]*gate{
		GateReserve: newGate(),
		GateCommit:  newGate(),
	}}
}

// Hold arms the pause point. Requests already blocked at it keep waiting.
// Re-arming after a release opens a fresh release channel, otherwise the old
// closed channel would let new requests pass straight through.
func (gs *Gates) Hold(name string) {
	g := gs.get(name)
	g.mu.Lock()
	defer g.mu.Unlock()
	if !g.held {
		g.resetLocked()
	}
	g.held = true
}

// Release lets every currently and subsequently blocked request pass until
// the next Hold. The arming flag stays on but the release channel is opened.
func (gs *Gates) Release(name string) {
	g := gs.get(name)
	g.mu.Lock()
	defer g.mu.Unlock()
	if !g.held {
		return
	}
	g.held = false
	close(g.released)
}

// Status reports whether the gate is armed and how many requests are blocked.
func (gs *Gates) Status(name string) (held bool, blocked int) {
	g := gs.get(name)
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.held, g.blocked
}

// wait blocks while the gate is held. A zero or negative timeout waits
// forever. The store calls this outside its own mutex.
func (gs *Gates) wait(name string, timeout time.Duration) error {
	g := gs.get(name)
	g.mu.Lock()
	if !g.held {
		g.mu.Unlock()
		return nil
	}
	g.blocked++
	ch := g.released
	g.mu.Unlock()

	timedOut := false
	if timeout <= 0 {
		<-ch
	} else {
		t := time.NewTimer(timeout)
		select {
		case <-ch:
		case <-t.C:
			timedOut = true
		}
		t.Stop()
	}

	// Every registered waiter leaves exactly once, whether released or timed
	// out, so the blocked count stays accurate across Hold/Release cycles.
	g.mu.Lock()
	g.blocked--
	g.mu.Unlock()
	if timedOut {
		return ErrGateTimeout
	}
	return nil
}

func (gs *Gates) get(name string) *gate {
	g, ok := gs.gates[name]
	if !ok {
		// Unknown pause points degrade to a never-armed no-op gate.
		g = newGate()
		gs.mu.Lock()
		if existing, ok := gs.gates[name]; ok {
			g = existing
		} else {
			gs.gates[name] = g
		}
		gs.mu.Unlock()
	}
	return g
}
