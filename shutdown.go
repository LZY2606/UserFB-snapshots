package rpc2

import (
	"context"
	"sync"
)

// drainGate is the server-wide shutdown state shared by every Client served
// by a Server. It tracks how many top-level (peer-initiated) requests are
// still being handled and how many reverse calls (server-initiated calls back
// into the peer) are still outstanding. Draining is complete when shutdown
// has begun and both counters reach zero.
type drainGate struct {
	mu       sync.Mutex
	draining bool
	force    bool
	active   int // top-level requests currently being handled
	reverse  int // reverse calls currently awaiting a response
	done     chan struct{}
	doneOnce sync.Once
}

func newDrainGate() *drainGate {
	return &drainGate{done: make(chan struct{})}
}

// beginDrain makes every connection stop accepting new top-level requests and
// new reverse calls that are not explicitly associated with an in-flight
// request.
func (g *drainGate) beginDrain() {
	g.mu.Lock()
	g.draining = true
	g.checkDoneLocked()
	g.mu.Unlock()
}

func (g *drainGate) isDraining() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.draining
}

func (g *drainGate) isShuttingDown() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.draining || g.force
}

func (g *drainGate) isForced() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.force
}

// checkDoneLocked closes done once draining has begun and no accepted work is
// left. The caller must hold g.mu.
func (g *drainGate) checkDoneLocked() {
	if g.draining && g.active == 0 && g.reverse == 0 {
		g.doneOnce.Do(func() { close(g.done) })
	}
}

// enterTopLevel reserves a slot for a newly received top-level request.
// It reports false if the server has begun shutting down, in which case the
// request must be rejected rather than dispatched.
func (g *drainGate) enterTopLevel() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.draining || g.force {
		return false
	}
	g.active++
	return true
}

func (g *drainGate) leaveTopLevel() {
	g.mu.Lock()
	g.active--
	g.checkDoneLocked()
	g.mu.Unlock()
}

// beginReverse reports whether a reverse call to the peer may be sent and,
// when it may, reserves a slot for it. After draining starts a reverse call is
// only allowed when the caller passes the context of a context-aware handler
// whose top-level request is still running on this same connection. Every
// successful beginReverse must be paired with exactly one leaveReverse.
func (g *drainGate) beginReverse(conn *Client, scope *requestScope) bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.force {
		return false
	}
	if g.draining {
		if scope == nil || scope.conn != conn || scope.finished {
			return false
		}
	}
	g.reverse++
	return true
}

// allowAssociatedReverse reports whether a notification associated with the
// given scope may still be sent during draining. Notifications have no reply,
// so no slot is reserved.
func (g *drainGate) allowAssociatedReverse(conn *Client, scope *requestScope) bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.force {
		return false
	}
	if g.draining {
		return scope != nil && scope.conn == conn && !scope.finished
	}
	return true
}

func (g *drainGate) leaveReverse() {
	g.mu.Lock()
	g.reverse--
	g.checkDoneLocked()
	g.mu.Unlock()
}

// forceDrain gives up on graceful draining. Waiters are released immediately,
// without waiting for handlers or blocked codec I/O.
func (g *drainGate) forceDrain() {
	g.mu.Lock()
	g.force = true
	g.doneOnce.Do(func() { close(g.done) })
	g.mu.Unlock()
}

// requestScope identifies one top-level request being handled by a server
// connection. It is the explicit association between an in-flight request and
// the reverse calls made on its behalf: handlers registered with
// HandleWithContext receive a context carrying this scope and can pass that
// same context to CallWithContext or NotifyWithContext.
type requestScope struct {
	conn *Client
	gate *drainGate
	// finished is guarded by gate.mu.
	finished bool
}

type requestScopeKey struct{}

// context returns the handler context that carries this scope. Only handlers
// registered through HandleWithContext or (*Client).HandleWithContext receive
// it.
func (s *requestScope) context() context.Context {
	return context.WithValue(context.Background(), requestScopeKey{}, s)
}

func scopeFromContext(ctx context.Context) *requestScope {
	if ctx == nil {
		return nil
	}
	scope, _ := ctx.Value(requestScopeKey{}).(*requestScope)
	return scope
}

// finish marks the associated top-level request as done. It must be called
// exactly once, after the handler (and, for a call, its response) is done.
func (s *requestScope) finish() {
	g := s.gate
	g.mu.Lock()
	s.finished = true
	g.active--
	g.checkDoneLocked()
	g.mu.Unlock()
}
