package melody

import (
	"context"
	"sync"

	"github.com/gorilla/websocket"
)

// shutdownState holds the irreversible graceful-shutdown coordination for a
// Melody instance. It is deliberately separate from the immediate
// Close/CloseWithMsg path: Close keeps its original forceful semantics while
// Shutdown drains work that was already accepted.
type shutdownState struct {
	mu sync.Mutex

	// started is flipped once by the first effective Shutdown call. The
	// admission decisions for upgrades and message callbacks take this same
	// lock, so their ordering relative to the switch is deterministic.
	started bool

	// done is closed when the whole shutdown sequence (upgrade handoffs,
	// accepted callbacks, pending writes, close frames and disconnect
	// notifications) has finished.
	done chan struct{}

	// result is the shared outcome of the first effective Shutdown call:
	// nil for a clean drain, or the first context's error when its deadline
	// (or cancellation) forced the teardown.
	result error

	forceOnce sync.Once
	// forceDone is closed exactly once when the first Shutdown context is
	// done before the clean drain completed.
	forceDone chan struct{}

	// upgradeWG tracks Upgrade calls that passed the admission gate before
	// the shutdown switch. Each ticket is released only after the upgrade
	// failed or its session was handed off to the draining registry.
	upgradeWG sync.WaitGroup

	// sessionWG tracks per-session drain goroutines.
	sessionWG sync.WaitGroup

	// sessions is the set of sessions owned by the shutdown sequence.
	sessions map[*Session]struct{}
}

func newShutdownState() *shutdownState {
	return &shutdownState{
		done:      make(chan struct{}),
		forceDone: make(chan struct{}),
		sessions:  make(map[*Session]struct{}),
	}
}

// isStarted reports whether the irreversible shutdown switch has happened.
func (sh *shutdownState) isStarted() bool {
	sh.mu.Lock()
	defer sh.mu.Unlock()
	return sh.started
}

// forceFired reports whether the first context forced the teardown deadline.
func (sh *shutdownState) forceFired() bool {
	select {
	case <-sh.forceDone:
		return true
	default:
		return false
	}
}

// upgradeTicket is the work unit for an HTTP upgrade that passed the
// pre-upgrade admission gate.
type upgradeTicket struct {
	sh   *shutdownState
	once sync.Once
}

func (t *upgradeTicket) release() {
	t.once.Do(func() {
		t.sh.upgradeWG.Done()
	})
}

// admitUpgrade orders a new upgrade against the shutdown switch.
//
// It returns nil when shutdown has already started; the caller must answer
// with HTTP 503 and ErrShuttingDown. Otherwise the ticket is counted in
// upgradeWG and the caller must release it once the upgrade failed or the
// resulting session has been handed off.
func (sh *shutdownState) admitUpgrade() *upgradeTicket {
	sh.mu.Lock()
	defer sh.mu.Unlock()

	if sh.started {
		return nil
	}

	sh.upgradeWG.Add(1)
	return &upgradeTicket{sh: sh}
}

// attachLocked registers a session with the shutdown sequence. The caller
// must hold sh.mu. It marks the session drain-owned and starts the per-session
// drain goroutine.
func (sh *shutdownState) attachLocked(s *Session) {
	sh.sessions[s] = struct{}{}

	s.drainActive.Store(true)

	sh.sessionWG.Add(1)
	go s.shutdownDrain()
}

// handOffSession is called after a successful Upgrade. Under the shutdown
// lock it decides whether the fresh socket belongs to the draining instance
// or must be reaped because the forced deadline already elapsed.
//
// It returns reap=true when the upgrade finished after the force deadline:
// the caller must close the new connection and must not fire HandleConnect.
// Otherwise it returns draining=true when shutdown is in progress and the
// session has been attached to the drain registry.
func (sh *shutdownState) handOffSession(s *Session) (reap bool, draining bool) {
	sh.mu.Lock()
	defer sh.mu.Unlock()

	select {
	case <-sh.forceDone:
		return true, false
	default:
	}

	if sh.started {
		sh.attachLocked(s)
		return false, true
	}

	return false, false
}

func (sh *shutdownState) removeSession(s *Session) {
	sh.mu.Lock()
	delete(sh.sessions, s)
	sh.mu.Unlock()
}

// triggerForce closes every transport owned by the shutdown sequence and
// records the first context's error as the shared shutdown result. It is
// idempotent and never waits for user callbacks.
func (sh *shutdownState) triggerForce(err error) {
	sh.forceOnce.Do(func() {
		sh.mu.Lock()
		if sh.result == nil {
			sh.result = err
		}
		close(sh.forceDone)

		conns := make([]*websocket.Conn, 0, len(sh.sessions))
		for s := range sh.sessions {
			conns = append(conns, s.conn)
		}
		sh.mu.Unlock()

		// Close outside the lock: Close is a transport operation and must
		// not run while holding the coordination mutex.
		for _, conn := range conns {
			_ = conn.Close()
		}
	})
}

// complete closes the shared done channel after the orchestrator has waited
// for all upgrade handoffs and session drains.
func (sh *shutdownState) complete() {
	sh.mu.Lock()
	if sh.result == nil {
		sh.result = nil
	}
	close(sh.done)
	sh.mu.Unlock()
}

// Shutdown gracefully stops the instance from accepting new work and drains
// requests that were already accepted.
//
// The first effective call (non-nil context that is not already done) starts
// an irreversible shutdown. Its context determines the forced teardown
// deadline: when it expires, all transports are closed and that context's
// error is returned. Already admitted callbacks are never killed; they run
// once and their replies are flushed when possible before the 1001 close
// frame. Shutdown returns nil only after upgrade work, callbacks, pending
// writes, close frames and disconnect notifications have all finished.
//
// Nil context returns ErrInvalidContext; an already canceled context returns
// its error. Neither changes the instance. Later Shutdown calls join the same
// result; their own contexts only bound their individual wait.
func (m *Melody) Shutdown(ctx context.Context) error {
	if ctx == nil {
		return ErrInvalidContext
	}
	if err := ctx.Err(); err != nil {
		return err
	}

	sh := m.shut

	sh.mu.Lock()
	if sh.started {
		done := sh.done
		sh.mu.Unlock()
		return m.waitForShutdown(ctx, done)
	}

	sh.started = true

	// Attach drains to every session already registered. Sessions handed off
	// by upgrades stuck in Upgrade attach themselves later, and their
	// admission tickets keep the orchestrator waiting until the handoff.
	for _, s := range m.hub.all() {
		sh.attachLocked(s)
	}
	sh.mu.Unlock()

	go m.runShutdown()

	select {
	case <-sh.done:
		sh.mu.Lock()
		err := sh.result
		sh.mu.Unlock()
		return err
	case <-ctx.Done():
		// The first context owns the force deadline.
		sh.triggerForce(ctx.Err())
		return ctx.Err()
	}
}

// waitForShutdown joins an already-started shutdown. The caller's context
// only limits this wait; it never extends the deadline or reopens anything.
func (m *Melody) waitForShutdown(ctx context.Context, done <-chan struct{}) error {
	select {
	case <-done:
		m.shut.mu.Lock()
		err := m.shut.result
		m.shut.mu.Unlock()
		return err
	case <-ctx.Done():
		return ctx.Err()
	}
}

// runShutdown is the background orchestrator for the first effective call.
func (m *Melody) runShutdown() {
	sh := m.shut

	// Every upgrade admitted before the switch is still inside Upgrade or
	// about to hand its session off. Wait for its ticket release.
	sh.upgradeWG.Wait()

	// Every existing and late-handed-off session runs a drain goroutine.
	sh.sessionWG.Wait()

	// All connections are drained and disconnected. Mark the ordinary
	// instance state closed so Broadcast/Sessions/HandleRequest keep their
	// closed semantics afterwards. The graceful path never used hub.exit,
	// so no immediate close frames were broadcast here.
	m.hub.markShutdownClosed()

	sh.complete()
}

// admitMessage is the boundary at which an incoming message is accepted for
// processing. It is ordered against the shutdown switch through sh.mu:
// either the message is counted in cbWG before the switch (and runs exactly
// once), or the switch won and the message never starts a callback.
func (sh *shutdownState) admitMessage(s *Session) bool {
	sh.mu.Lock()
	defer sh.mu.Unlock()

	if sh.started {
		return false
	}

	s.cbWG.Add(1)
	return true
}

// shutdownDrain performs the per-connection graceful teardown for a session
// owned by Shutdown. It runs in its own goroutine counted by sessionWG.
func (s *Session) shutdownDrain() {
	sh := s.melody.shut
	defer sh.sessionWG.Done()

	// 1. Wait for all callbacks admitted before the switch to return. In
	// sequential mode the callback runs inline in readPump and is counted
	// around the call; in concurrent mode it runs in a tracked goroutine.
	s.cbWG.Wait()

	// 2. Seal new send admission. Everything that already entered output
	// (or was dequeued and is being written) remains a pending reply.
	s.sealSendAdmission()

	// 3. Flush pending data frames. A barrier enqueued behind them is
	// processed by the single writePump only after each preceding frame was
	// written and its sent callback returned.
	if !sh.forceFired() {
		ack := make(chan struct{})
		if s.enqueueControl(envelope{barrier: true, ack: ack}) {
			select {
			case <-ack:
			case <-s.outputDone:
			case <-sh.forceDone:
			}
		}
	}

	// 4. Send the 1001 going-away frame only after the reply frames are out.
	if !sh.forceFired() {
		ack := make(chan struct{})
		closeEnv := envelope{
			t:   websocket.CloseMessage,
			msg: websocket.FormatCloseMessage(CloseGoingAway, "shutdown complete"),
			ack: ack,
		}
		if s.enqueueControl(closeEnv) {
			select {
			case <-ack:
			case <-s.outputDone:
			case <-sh.forceDone:
			}
		}
	}

	// 5. Reap the transport. The force path may already have closed it;
	// close is idempotent and also closes outputDone exactly once.
	s.close()

	// 6. Wait for readPump (the HandleRequest goroutine) to leave its read
	// loop. Phase 5 closed the transport, which unblocks ReadMessage; the
	// request goroutine then marks readEnded and waits for drainDone.
	<-s.readEnded

	// 7. Remove the session from the registries and fire the disconnect
	// callback exactly once, after every accepted callback and write above.
	s.melody.hub.unregister(s)
	sh.removeSession(s)
	s.melody.disconnectHandler(s)

	close(s.drainDone)
}

// enqueueControl puts a drain control envelope into the output queue without
// the non-blocking user-Write drop policy. It returns false if the session
// transport is already gone (outputDone closed).
func (s *Session) enqueueControl(env envelope) bool {
	select {
	case s.output <- env:
		return true
	case <-s.outputDone:
		return false
	}
}

// sealSendAdmission marks the connection's new-send gate closed.
func (s *Session) sealSendAdmission() {
	s.sealMu.Lock()
	s.sendSealed = true
	s.sealMu.Unlock()
}

// sendAdmissionError enforces the post-seal write gate.
func (s *Session) sendAdmissionError() error {
	s.sealMu.Lock()
	sealed := s.sendSealed
	s.sealMu.Unlock()

	if sealed {
		return ErrShuttingDown
	}
	if s.closed() {
		return ErrSessionClosed
	}
	return nil
}

// markReadEnded is called by the HandleRequest goroutine after readPump
// returns for a drain-owned session.
func (s *Session) markReadEnded() {
	close(s.readEnded)
}

// drainActive reports whether Shutdown owns this session's teardown.
func (s *Session) drainIsActive() bool {
	return s.drainActive.Load()
}
