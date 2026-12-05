// Package app implements the drag-and-drop session protocol in memory.
//
// The protocol has three phases:
//
//  1. begin: the source publishes lightweight metadata and the formats it can
//     offer. No export content is produced at this point.
//  2. accept: the target confirms interest and one format is chosen using a
//     fixed priority. Only now is content generation requested; it runs
//     asynchronously and can be released by a later cancel.
//  3. complete: generation results are delivered to the placement that
//     requested them, exactly once.
//
// A completed import is bound to the target and placement that accepted it, so
// a session from drag #1 can never land on the placement of drag #2. A drag
// that was cancelled or invalidated can never deliver.
package app

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// FormatPriority is the explicit target-side preference, richest first.
// The public normal case (source offers both formats, target supports both,
// expected "选择application/x-fragment") pins application/x-fragment above
// text/plain: a fragment preserves structure that plain text drops. text/plain
// stays as the fallback for sources that cannot offer a fragment.
var FormatPriority = []string{"application/x-fragment", "text/plain"}

var (
	ErrUnknownSession = errors.New("unknown session")
	ErrInvalidState   = errors.New("operation not allowed in current session state")
	ErrAlreadyDone    = errors.New("session already completed an import")
	ErrNotConfirmed   = errors.New("session was never confirmed by a target")
	ErrNoTarget       = errors.New("session has no accepting target")
)

// State is the lifecycle state of a drag session.
type State string

const (
	StateAdvertising State = "advertising" // metadata published, no target accepted yet
	StateGenerating  State = "generating"  // target accepted, generation in flight
	StateReady       State = "ready"       // generated, not yet placed
	StateDelivered   State = "delivered"   // placed exactly once
	StateCancelled   State = "cancelled"   // drag cancelled; nothing may be placed
	StateInvalid     State = "invalid"     // source closed before a target confirmed
)

func stateTerminal(s State) bool {
	return s == StateDelivered || s == StateCancelled || s == StateInvalid
}

// Options controls simulated export cost.
type Options struct {
	// Bytes is the size of the generated export payload.
	Bytes int
	// GenerationDelay simulates expensive work. Metadata is published without
	// paying it; only a confirmed accept pays it.
	GenerationDelay time.Duration
	// Chunks is how many cancellation checkpoints the simulated work has.
	Chunks int
	// MaxBytes caps per-session generated payload so a demo cannot exhaust
	// memory even if metadata advertises a huge fragment.
	MaxBytes int
}

// Metadata is the lightweight announcement published at begin time. It has a
// byte estimate, never the bytes.
type Metadata struct {
	ID        string    `json:"id"`
	Title     string    `json:"title"`
	Source    string    `json:"source"`
	Formats   []string  `json:"formats"`
	Bytes     int       `json:"bytes"`
	CreatedAt time.Time `json:"createdAt"`
}

// Event records one protocol transition for auditability.
type Event struct {
	At    time.Time `json:"at"`
	Type  string    `json:"type"`
	State State     `json:"state"`
	Note  string    `json:"note,omitempty"`
}

// ImportRequest says which target placement wants the content. Supported
// optionally narrows what the target can render; nil means the fixed priority.
type ImportRequest struct {
	TargetID  string   `json:"targetId"`
	Placement string   `json:"placement"`
	Supported []string `json:"supported,omitempty"`
}

// Session is a drag session; fields are guarded by Mu.
type Session struct {
	mu   sync.Mutex
	id   string
	meta Metadata

	state     State
	accepted  bool
	format    string
	targetID  string
	placement string
	// targetPlacement pins the drop point that was current when the target
	// confirmed. A later drag mints a new token, making this one stale.
	targetPlacement string
	// sourceClosed records that the source window closed after confirmation.
	sourceClosed bool

	generation uint64 // bumped on accept and cancel; stale generators abort
	genDone    bool
	waiters    map[uint64]chan struct{}
	waiterSeq  uint64

	delivered bool
	content   string
	events    []Event
}

// Gate lets the demo/tests decide when generation is allowed to finish in
// order to exercise completion ordering. While closed, generators park.
type Gate struct {
	mu      sync.Mutex
	open    bool
	waiters []chan struct{}
}

func NewGate(open bool) *Gate { return &Gate{open: open} }

// Open releases every parked and future generation for this gate.
func (g *Gate) Open() {
	g.mu.Lock()
	if !g.open {
		g.open = true
		for _, ch := range g.waiters {
			close(ch)
		}
		g.waiters = nil
	}
	g.mu.Unlock()
}

func (g *Gate) wait() {
	g.mu.Lock()
	if g.open {
		g.mu.Unlock()
		return
	}
	ch := make(chan struct{})
	g.waiters = append(g.waiters, ch)
	g.mu.Unlock()
	<-ch
}

// Server owns all sessions and completion-order gates.
type Server struct {
	mu       sync.Mutex
	sessions map[string]*Session
	gates    map[string]*Gate
	targets  map[string]*Target
	nextID   int
	opts     Options
}

// New returns an empty server.
func New(opts Options) *Server {
	if opts.Bytes < 1 {
		opts.Bytes = 256 * 1024
	}
	if opts.Chunks < 1 {
		opts.Chunks = 4
	}
	if opts.GenerationDelay <= 0 {
		opts.GenerationDelay = 20 * time.Millisecond
	}
	if opts.MaxBytes < 1 {
		opts.MaxBytes = 8 << 20
	}
	return &Server{
		sessions: map[string]*Session{},
		gates:    map[string]*Gate{},
		targets:  map[string]*Target{},
		opts:     opts,
	}
}

// SetGate installs the completion-order control for a session. nil restores
// automatic completion.
func (s *Server) SetGate(id string, g *Gate) error {
	sess := s.get(id)
	if sess == nil {
		return ErrUnknownSession
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if g == nil {
		delete(s.gates, id)
	} else {
		s.gates[id] = g
	}
	return nil
}

// HoldGate installs (or keeps) a closed completion gate for a session. It is
// safe to call before or after accept; generation samples it before commit.
func (s *Server) HoldGate(id string) error {
	if s.get(id) == nil {
		return ErrUnknownSession
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.gates[id]; !ok {
		s.gates[id] = NewGate(false)
	}
	return nil
}

// ReleaseGate opens the session's completion gate so held generations commit.
func (s *Server) ReleaseGate(id string) error {
	if s.get(id) == nil {
		return ErrUnknownSession
	}
	s.mu.Lock()
	g, ok := s.gates[id]
	if !ok {
		g = NewGate(false)
		s.gates[id] = g
	}
	s.mu.Unlock()
	g.Open()
	return nil
}

func (s *Server) gateFor(id string) *Gate {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.gates[id]
}

// Begin registers a source advertisement and returns metadata only. No export
// content is produced here, which is the whole point: dragging begins with
// cheap metadata.
func (s *Server) Begin(m Metadata) (Snapshot, error) {
	s.mu.Lock()
	if m.ID == "" {
		s.nextID++
		m.ID = fmt.Sprintf("s%d", s.nextID)
	}
	if _, dup := s.sessions[m.ID]; dup {
		s.mu.Unlock()
		return Snapshot{}, fmt.Errorf("duplicate session id %q", m.ID)
	}
	s.mu.Unlock()

	if len(m.Formats) == 0 {
		m.Formats = append([]string{}, FormatPriority...)
	}
	sortFormats(m.Formats)
	m.Formats = append([]string{}, m.Formats...)
	if m.CreatedAt.IsZero() {
		m.CreatedAt = time.Now().UTC()
	}
	sess := &Session{
		id:      m.ID,
		meta:    m,
		state:   StateAdvertising,
		waiters: map[uint64]chan struct{}{},
	}
	sess.addEventLocked("begin")
	s.mu.Lock()
	s.sessions[m.ID] = sess
	s.mu.Unlock()
	return sess.snapshot(), nil
}

// sortFormats orders the offered formats by target preference.
func sortFormats(formats []string) {
	rank := func(f string) int {
		for i, p := range FormatPriority {
			if f == p {
				return i
			}
		}
		return len(FormatPriority)
	}
	sort.SliceStable(formats, func(i, j int) bool { return rank(formats[i]) < rank(formats[j]) })
}

// SelectFormat applies the explicit target priority: the first format in
// priority order that both the source offers and the target supports.
func SelectFormat(offered, supported []string) (string, bool) {
	has := func(list []string, v string) bool {
		for _, x := range list {
			if x == v {
				return true
			}
		}
		return false
	}
	for _, f := range FormatPriority {
		if has(offered, f) && has(supported, f) {
			return f, true
		}
	}
	return "", false
}

// Accept is the target's confirmation; it starts asynchronous generation and
// returns the chosen format. A duplicate accept is idempotent.
func (s *Server) Accept(id string, req ImportRequest) (string, error) {
	sess := s.get(id)
	if sess == nil {
		return "", ErrUnknownSession
	}
	sess.mu.Lock()
	switch sess.state {
	case StateAdvertising:
	case StateGenerating, StateReady, StateDelivered:
		f := sess.format
		sess.mu.Unlock()
		return f, nil
	default:
		st := sess.state
		sess.mu.Unlock()
		return "", fmt.Errorf("%w: %s", ErrInvalidState, st)
	}
	if req.TargetID != "" {
		if _, ok := s.targetForLocked(req.TargetID); !ok {
			sess.mu.Unlock()
			return "", fmt.Errorf("%w: target %q is not available", ErrInvalidState, req.TargetID)
		}
	}
	supported := req.Supported
	if len(supported) == 0 {
		if t, ok := s.targetForLocked(req.TargetID); ok && len(t.Supports) > 0 {
			supported = t.Supports
		} else {
			supported = FormatPriority
		}
	}
	format, ok := SelectFormat(sess.meta.Formats, supported)
	if !ok {
		sess.mu.Unlock()
		return "", fmt.Errorf("%w: target supports no offered format", ErrInvalidState)
	}
	sess.accepted = true
	sess.format = format
	sess.targetID = req.TargetID
	sess.placement = req.Placement
	if t, ok := s.targetForLocked(req.TargetID); ok {
		if sess.placement == "" {
			sess.placement = t.Placement
		}
		sess.targetPlacement = t.Placement
	}
	sess.state = StateGenerating
	sess.generation++
	sess.genDone = false
	token := sess.generation
	sess.addEventLocked("accept:" + format)
	sess.mu.Unlock()

	go s.generate(sess, token, format)
	return format, nil
}

func (s *Server) generate(sess *Session, token uint64, format string) {
	// Simulated export work: several chunks, checking for cancellation between
	// each. The delay is paid only here, after the target confirmed.
	chunks := s.opts.Chunks
	step := s.opts.GenerationDelay / time.Duration(chunks)
	if step < time.Microsecond {
		step = time.Microsecond
	}
	for i := 0; i < chunks; i++ {
		time.Sleep(step)
		sess.mu.Lock()
		if sess.generation != token || stateTerminal(sess.state) {
			sess.mu.Unlock()
			return
		}
		sess.mu.Unlock()
	}
	size := sess.meta.Bytes
	if size <= 0 {
		size = s.opts.Bytes
	}
	if max := s.opts.MaxBytes; size > max {
		size = max
	}
	payload := body(size)

	// Completion-order control is sampled here, so a hold issued at any point
	// before the payload is committed takes effect.
	if gate := s.gateFor(sess.id); gate != nil {
		gate.wait()
	}

	sess.mu.Lock()
	defer sess.mu.Unlock()
	if sess.generation != token || stateTerminal(sess.state) {
		return
	}
	if sess.state != StateGenerating {
		return
	}
	if sess.targetID == "" {
		// The only target went away mid-generation: terminate.
		sess.state = StateCancelled
		sess.genDone = true
		sess.releaseWaitersLocked()
		sess.addEventLocked("generation-terminated:no-target")
		return
	}
	sess.content = wrap(format, payload)
	sess.genDone = true
	sess.state = StateReady
	sess.addEventLocked("generated")
	sess.releaseWaitersLocked()
}

func body(n int) string {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte('a' + i%26)
	}
	return string(b)
}

func wrap(format, payload string) string {
	switch format {
	case "text/plain":
		return payload
	case "application/x-fragment":
		return "<fragment>" + payload + "</fragment>"
	default:
		return payload
	}
}

// WaitForGenerated blocks until the session finishes generating, is cancelled,
// or is invalidated. Cancelling during generation releases every waiter (this
// is also how the UI's progress promise is released). The returned snapshot is
// safe to inspect.
func (s *Server) WaitForGenerated(id string, timeout time.Duration) (Snapshot, error) {
	sess := s.get(id)
	if sess == nil {
		return Snapshot{}, ErrUnknownSession
	}
	sess.mu.Lock()
	if sess.state != StateGenerating {
		sn := sess.snapshotLocked()
		sess.mu.Unlock()
		return sn, nil
	}
	sess.waiterSeq++
	key := sess.waiterSeq
	ch := make(chan struct{})
	sess.waiters[key] = ch
	sess.mu.Unlock()

	var expired bool
	if timeout <= 0 {
		<-ch
	} else {
		timer := time.NewTimer(timeout)
		select {
		case <-ch:
		case <-timer.C:
			expired = true
		}
		timer.Stop()
	}

	sess.mu.Lock()
	delete(sess.waiters, key)
	sn := sess.snapshotLocked()
	sess.mu.Unlock()
	if expired {
		return sn, fmt.Errorf("timed out waiting for generation")
	}
	return sn, nil
}

func (sess *Session) releaseWaitersLocked() {
	for _, ch := range sess.waiters {
		close(ch)
	}
	sess.waiters = map[uint64]chan struct{}{}
}

// Cancel aborts a drag (dropped nowhere, escape, etc.). It never generates.
// If it arrives during generation the generation is released and terminated
// when it is the only target. A delivered import cannot be un-placed.
func (s *Server) Cancel(id, reason string, targetGone bool) error {
	sess := s.get(id)
	if sess == nil {
		return ErrUnknownSession
	}
	sess.mu.Lock()
	defer sess.mu.Unlock()
	sess.addEventLocked("cancel:" + reason)
	if targetGone {
		sess.targetID = ""
	}
	switch sess.state {
	case StateDelivered:
		return fmt.Errorf("%w: delivered content cannot be cancelled", ErrAlreadyDone)
	case StateCancelled, StateInvalid:
		return nil
	case StateAdvertising:
		sess.state = StateCancelled
		sess.releaseWaitersLocked()
		return nil
	default:
		sess.state = StateCancelled
		sess.generation++ // invalidate the in-flight generator
		sess.releaseWaitersLocked()
		sess.addEventLocked("generation-terminated")
		return nil
	}
}

// CloseSource simulates the source window closing. Already confirmed
// generation may finish and be imported exactly once; an unconfirmed session
// is immediately invalidated and can never be accepted.
func (s *Server) CloseSource(id string) error {
	sess := s.get(id)
	if sess == nil {
		return ErrUnknownSession
	}
	sess.mu.Lock()
	defer sess.mu.Unlock()
	sess.addEventLocked("close-source")
	switch sess.state {
	case StateAdvertising:
		sess.state = StateInvalid
		sess.releaseWaitersLocked()
	case StateGenerating, StateReady:
		sess.sourceClosed = true // confirmed: generation and one import survive
	}
	return nil
}

// Complete delivers generated content to the accepting target's placement.
// It succeeds at most once, only for a confirmed session whose generation is
// ready, and only for the target/placement that accepted. This is the guard
// that keeps a stale result off a new drag's drop point.
func (s *Server) Complete(id string, req ImportRequest) (string, error) {
	sess := s.get(id)
	if sess == nil {
		return "", ErrUnknownSession
	}
	sess.mu.Lock()
	defer sess.mu.Unlock()
	if sess.state == StateDelivered || sess.delivered {
		return "", ErrAlreadyDone
	}
	if !sess.accepted || sess.targetID == "" {
		return "", ErrNotConfirmed
	}
	if sess.state == StateCancelled || sess.state == StateInvalid {
		return "", fmt.Errorf("%w: %s", ErrInvalidState, sess.state)
	}
	if req.TargetID != "" && req.TargetID != sess.targetID {
		return "", fmt.Errorf("%w: target mismatch", ErrInvalidState)
	}
	if req.Placement != "" && sess.placement != "" && req.Placement != sess.placement {
		return "", fmt.Errorf("%w: stale placement", ErrInvalidState)
	}
	// A new drag mints a new drop point. Content confirmed for an older drop
	// point must never be placed at the current one.
	if sess.targetID != "" && sess.targetPlacement != "" {
		if cur, ok := s.targetForLocked(sess.targetID); ok && cur.Placement != "" && cur.Placement != sess.targetPlacement {
			return "", fmt.Errorf("%w: drop point moved on", ErrInvalidState)
		}
	}
	if !sess.genDone || sess.state != StateReady {
		return "", fmt.Errorf("%w: content not ready", ErrInvalidState)
	}
	sess.state = StateDelivered
	sess.delivered = true
	sess.addEventLocked("delivered:" + sess.format)
	return sess.content, nil
}

// Target is a receiving window's drop-point state. A fresh placement token
// is minted for every new drag, so content confirmed for an older drag can
// never be placed at the point of a newer one.
type Target struct {
	ID        string   `json:"id"`
	Supports  []string `json:"supports"`
	Placement string   `json:"placement"`
	Seq       int      `json:"seq"`
}

// SetTarget registers (or updates) a target window's support list.
func (s *Server) SetTarget(t Target) Target {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.targets == nil {
		s.targets = map[string]*Target{}
	}
	t.Supports = append([]string{}, t.Supports...)
	cp := t
	s.targets[t.ID] = &cp
	return cp
}

// RotateTarget mints a new placement token for the target. Called when a
// fresh drag begins (new drag => new drop point) and after each import.
func (s *Server) RotateTarget(id string) (Target, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	t, ok := s.targets[id]
	if !ok {
		return Target{}, ErrUnknownSession
	}
	t.Seq++
	t.Placement = fmt.Sprintf("%s-drop-%d", id, t.Seq)
	cp := *t
	cp.Supports = append([]string{}, t.Supports...)
	return cp, nil
}

// Placement returns the target's current drop-point token. Confirmed sessions
// carry the token they accepted; content may only be placed while that token
// is still the current one.
func (s *Server) Placement(id string) string {
	s.mu.Lock()
	defer s.mu.Unlock()
	if t, ok := s.targets[id]; ok {
		return t.Placement
	}
	return ""
}

// GetTarget returns a target's current drop point.
func (s *Server) GetTarget(id string) (Target, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	t, ok := s.targets[id]
	if !ok {
		return Target{}, ErrUnknownSession
	}
	cp := *t
	cp.Supports = append([]string{}, t.Supports...)
	return cp, nil
}

// Snapshot is the wire view of a session.
type Snapshot struct {
	ID           string   `json:"id"`
	State        State    `json:"state"`
	Metadata     Metadata `json:"metadata"`
	Accepted     bool     `json:"accepted"`
	Format       string   `json:"format,omitempty"`
	TargetID     string   `json:"targetId,omitempty"`
	Placement    string   `json:"placement,omitempty"`
	Delivered    bool     `json:"delivered"`
	Ready        bool     `json:"ready"`
	SourceClosed bool     `json:"sourceClosed"`
	ContentBytes int      `json:"contentBytes"`
	HasContent   bool     `json:"hasContent"`
	Events       []Event  `json:"events"`
}

func (sess *Session) snapshotLocked() Snapshot {
	return Snapshot{
		ID:           sess.id,
		State:        sess.state,
		Metadata:     sess.meta,
		Accepted:     sess.accepted,
		Format:       sess.format,
		TargetID:     sess.targetID,
		Placement:    sess.placement,
		Delivered:    sess.delivered,
		Ready:        sess.state == StateReady || sess.state == StateDelivered,
		SourceClosed: sess.sourceClosed,
		ContentBytes: len(sess.content),
		HasContent:   sess.content != "",
		Events:       append([]Event{}, sess.events...),
	}
}

func (sess *Session) snapshot() Snapshot {
	sess.mu.Lock()
	defer sess.mu.Unlock()
	return sess.snapshotLocked()
}

// Get returns a snapshot by id.
func (s *Server) Get(id string) (Snapshot, error) {
	sess := s.get(id)
	if sess == nil {
		return Snapshot{}, ErrUnknownSession
	}
	return sess.snapshot(), nil
}

// List returns all sessions in deterministic creation order.
func (s *Server) List() []Snapshot {
	s.mu.Lock()
	ids := make([]string, 0, len(s.sessions))
	for id := range s.sessions {
		ids = append(ids, id)
	}
	s.mu.Unlock()
	sort.Slice(ids, func(i, j int) bool { return idLess(ids[i], ids[j]) })
	out := make([]Snapshot, 0, len(ids))
	for _, id := range ids {
		if sess := s.get(id); sess != nil {
			out = append(out, sess.snapshot())
		}
	}
	return out
}

func idLess(a, b string) bool {
	var ai, bi int
	_, ea := fmt.Sscanf(a, "s%d", &ai)
	_, eb := fmt.Sscanf(b, "s%d", &bi)
	if ea == nil && eb == nil {
		return ai < bi
	}
	return a < b
}

func (sess *Session) addEventLocked(typ string) {
	sess.events = append(sess.events, Event{At: time.Now().UTC(), Type: typ, State: sess.state})
}

func (s *Server) targetForLocked(id string) (Target, bool) {
	t, ok := s.targets[id]
	if !ok {
		return Target{}, false
	}
	cp := *t
	cp.Supports = append([]string{}, t.Supports...)
	return cp, true
}

// CloseTarget marks a target window gone and terminates the generation of
// every in-flight session it had accepted: with no target left there is
// nothing to deliver to. Unaccepted sessions are unaffected.
func (s *Server) CloseTarget(targetID string) []Snapshot {
	s.mu.Lock()
	delete(s.targets, targetID)
	var ids []string
	for id, sess := range s.sessions {
		sess.mu.Lock()
		if sess.targetID == targetID && !stateTerminal(sess.state) {
			ids = append(ids, id)
		}
		sess.mu.Unlock()
	}
	s.mu.Unlock()
	out := make([]Snapshot, 0, len(ids))
	for _, id := range ids {
		sess := s.get(id)
		if sess == nil {
			continue
		}
		sess.mu.Lock()
		sess.addEventLocked("target-gone")
		sess.targetID = ""
		switch sess.state {
		case StateGenerating, StateReady:
			sess.state = StateCancelled
			sess.generation++
			sess.releaseWaitersLocked()
			sess.addEventLocked("generation-terminated:no-target")
		}
		sn := sess.snapshotLocked()
		sess.mu.Unlock()
		out = append(out, sn)
	}
	return out
}

func (s *Server) get(id string) *Session {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.sessions[id]
}

// Reset clears all sessions and gates.
func (s *Server) Reset() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.sessions = map[string]*Session{}
	s.gates = map[string]*Gate{}
	s.targets = map[string]*Target{}
	s.nextID = 0
}
