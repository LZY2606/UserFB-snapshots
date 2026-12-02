// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtcp

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"sync/atomic"
	"time"
)

// KeyframeFeedbackKind selects the RTCP feedback message used to request a
// keyframe for one configured source.
type KeyframeFeedbackKind uint8

const (
	// KeyframePLI merges requests into Picture Loss Indication packets
	// (RFC 4585, payload-specific feedback FMT=1). The media SSRC is
	// carried in PictureLossIndication.MediaSSRC.
	KeyframePLI KeyframeFeedbackKind = iota
	// KeyframeFIR merges requests into FullIntraRequest packets
	// (RFC 5104, payload-specific feedback FMT=4). The media SSRC is
	// carried in the FIR entry together with the 8-bit command sequence.
	KeyframeFIR
)

// String returns the wire name of the feedback kind.
func (k KeyframeFeedbackKind) String() string {
	switch k {
	case KeyframePLI:
		return "PLI"
	case KeyframeFIR:
		return "FIR"
	default:
		return fmt.Sprintf("KeyframeFeedbackKind(%d)", uint8(k))
	}
}

// KeyframeState is the observable phase of a source's current request cycle.
type KeyframeState uint8

const (
	// KeyframeStateIdle means the source has no open cycle: no request has
	// arrived yet, or the previous cycle was completed, cancelled or
	// superseded by a subscription generation change.
	KeyframeStateIdle KeyframeState = iota
	// KeyframeStateMerged means requests carrying the same source and
	// subscription generation have been coalesced into one plan, and no
	// send of that plan has been committed by the upper layer yet.
	KeyframeStateMerged
	// KeyframeStatePendingSend means the current plan has RTCP bytes ready
	// for the upper layer and is waiting to be sent, retried after a failed
	// submit, or re-sent because the resend cooldown has elapsed.
	KeyframeStatePendingSend
	// KeyframeStateWaitingKeyframe means a send was committed successfully
	// and the merger is waiting for a keyframe belonging to the source's
	// current generation. Re-sends are paced by MinResendInterval.
	KeyframeStateWaitingKeyframe
	// KeyframeStateTimedOut means MaxWait elapsed without a keyframe
	// confirmation for the current generation. The cycle is finished and
	// its plan token can no longer acknowledge anything.
	KeyframeStateTimedOut
)

// String returns a stable textual name of the state.
func (s KeyframeState) String() string {
	switch s {
	case KeyframeStateIdle:
		return "idle"
	case KeyframeStateMerged:
		return "merged"
	case KeyframeStatePendingSend:
		return "pending-send"
	case KeyframeStateWaitingKeyframe:
		return "waiting-keyframe"
	case KeyframeStateTimedOut:
		return "timed-out"
	default:
		return fmt.Sprintf("KeyframeState(%d)", uint8(s))
	}
}

// Errors returned by the keyframe merger. Callers can use errors.Is to match
// them.
var (
	// ErrKeyframeInvalidConfig is returned when a source configuration is
	// incomplete or inconsistent.
	ErrKeyframeInvalidConfig = errors.New("rtcp: invalid keyframe source configuration")
	// ErrKeyframeTimeReversed is returned when a caller supplies a timestamp
	// earlier than the last accepted one for a source. Timestamps must be
	// monotonic.
	ErrKeyframeTimeReversed = errors.New("rtcp: keyframe merger timestamp went backwards")
	// ErrKeyframeUnknownSource is returned when a source name was never added.
	ErrKeyframeUnknownSource = errors.New("rtcp: unknown keyframe source")
	// ErrKeyframeEmptyRequester is returned when a request/revoke omits the
	// requester identity.
	ErrKeyframeEmptyRequester = errors.New("rtcp: keyframe requester id is empty")
	// ErrKeyframeStalePlan is returned when a send result carries a token
	// that is not the current cycle's plan token (for example a notification
	// for a plan of a previous generation or a finished cycle).
	ErrKeyframeStalePlan = errors.New("rtcp: keyframe plan token is not current")
	// ErrKeyframeNoCycle is returned when an operation needs an open cycle
	// but the source has none.
	ErrKeyframeNoCycle = errors.New("rtcp: no active keyframe request cycle")
	// ErrKeyframeUnknownRequester is returned by Revoke for an identity that
	// is not part of the current cycle.
	ErrKeyframeUnknownRequester = errors.New("rtcp: keyframe requester is not part of the current cycle")
	// ErrKeyframeGenerationMismatch is returned when a keyframe confirmation
	// names a subscription generation different from the source's current
	// generation.
	ErrKeyframeGenerationMismatch = errors.New("rtcp: keyframe confirmation generation does not match the current subscription generation")
)

// KeyframeSourceConfig configures one keyframe-request source. A source is
// registered under the unique Name; its wire identity is the pair
// (FeedbackSSRC, MediaSSRC).
type KeyframeSourceConfig struct {
	// Name is the unique stable handle used with KeyframeMerger.Source.
	Name string

	// Kind selects PLI or FIR encoding for this source. Every source may
	// independently choose either feedback format.
	Kind KeyframeFeedbackKind

	// MediaSSRC is the SSRC of the video source the feedback refers to.
	// For PLI it is written to PictureLossIndication.MediaSSRC. For FIR it
	// is written into the FIR entry SSRC (and also into the packet's common
	// media SSRC field, as on the wire).
	MediaSSRC uint32

	// FeedbackSSRC is the SSRC of the local feedback sender (the SSRC of the
	// party sending PLI/FIR).
	FeedbackSSRC uint32

	// Generation is the subscription generation ("订阅代") of this source
	// path. Requests merge only while the source stays on the same
	// generation; a generation change invalidates the previous plan.
	Generation uint64

	// MinResendInterval is the shortest interval between two send results
	// committed as successful for one cycle's plan. The cooldown starts only
	// after the upper layer reports a successful submit; a failed submit does
	// not advance it. Zero allows immediate re-sends.
	MinResendInterval time.Duration

	// MaxWait is the longest time one cycle stays open waiting for an actual
	// keyframe, measured from the first merged request of the cycle. Once it
	// elapses the cycle is reported as timed out and closed.
	MaxWait time.Duration

	// FIRInitialSequence is the 8-bit FIR command sequence used by the first
	// FIR cycle of the (FeedbackSSRC, MediaSSRC) pair. Every new cycle
	// advances the sequence by one modulo 256; retransmits within a cycle
	// keep it. It is ignored for PLI sources.
	FIRInitialSequence uint8
}

// KeyframePlanToken is the opaque handle of a single plan (one cycle). Tokens
// are issued by the merger and must be handed back with send results. A token
// of an old plan can never acknowledge a request of a later cycle or
// generation.
type KeyframePlanToken struct {
	id uint64
}

// String renders the token for logging. The internal id is not meaningful to
// callers.
func (t KeyframePlanToken) String() string {
	return fmt.Sprintf("kfplan-%016x", t.id)
}

// KeyframePlan is an immutable point-in-time snapshot of the single plan of
// a source cycle. Plan queries are repeatable and do not advance the cooldown
// or consume merged requests.
type KeyframePlan struct {
	token      KeyframePlanToken
	sourceName string
	kind       KeyframeFeedbackKind
	generation uint64
	cycleID    uint64
	state      KeyframeState
	sequence   uint8

	mergedRequests int
	requesters     []string
	sendCommits    int
	sendFailures   int

	createdAt  time.Time
	lastSendAt time.Time
	nextResend time.Time
	deadline   time.Time
	sendDue    bool

	packet Packet
	raw    []byte
}

// Token returns the opaque plan token to pass back to the source's result
// methods.
func (p *KeyframePlan) Token() KeyframePlanToken { return p.token }

// Source returns the configured source name.
func (p *KeyframePlan) Source() string { return p.sourceName }

// Kind returns the feedback encoding (PLI or FIR).
func (p *KeyframePlan) Kind() KeyframeFeedbackKind { return p.kind }

// Generation returns the subscription generation the plan belongs to.
func (p *KeyframePlan) Generation() uint64 { return p.generation }

// CycleID returns the monotonically increasing cycle number within the source.
func (p *KeyframePlan) CycleID() uint64 { return p.cycleID }

// State returns the observable phase at query time.
func (p *KeyframePlan) State() KeyframeState { return p.state }

// FIRSequence returns the FIR command sequence carried by the plan (zero for
// PLI).
func (p *KeyframePlan) FIRSequence() uint8 { return p.sequence }

// MergedRequests returns the number of request arrivals coalesced into the
// cycle.
func (p *KeyframePlan) MergedRequests() int { return p.mergedRequests }

// Requesters returns the sorted identities of the subscribers currently
// merged into the cycle.
func (p *KeyframePlan) Requesters() []string {
	return append([]string(nil), p.requesters...)
}

// SendCommits returns the number of successful send submissions reported for
// the plan.
func (p *KeyframePlan) SendCommits() int { return p.sendCommits }

// SendFailures returns the number of failed send submissions reported.
func (p *KeyframePlan) SendFailures() int { return p.sendFailures }

// CreatedAt returns the time the cycle started (first request).
func (p *KeyframePlan) CreatedAt() time.Time { return p.createdAt }

// LastSendAt returns the time of the last successful send commit, or the zero
// time if no send has been committed.
func (p *KeyframePlan) LastSendAt() time.Time { return p.lastSendAt }

// NextResendAt returns the earliest time at which a cooldown-governed resend
// becomes due, or the zero time when no cooldown is running.
func (p *KeyframePlan) NextResendAt() time.Time { return p.nextResend }

// Deadline returns the cycle's timeout deadline.
func (p *KeyframePlan) Deadline() time.Time { return p.deadline }

// SendDue reports whether the plan's bytes should be handed to the upper layer
// now: the first send, a retry after failure, or a resend after the cooldown.
func (p *KeyframePlan) SendDue() bool { return p.sendDue }

// Packet returns the encoded RTCP packet (*PictureLossIndication or
// *FullIntraRequest) backing the plan.
func (p *KeyframePlan) Packet() Packet { return p.packet }

// Bytes returns a copy of the marshaled RTCP bytes to hand to the upper
// layer's sender. The bytes are produced by the Pion RTCP codec.
func (p *KeyframePlan) Bytes() []byte { return append([]byte(nil), p.raw...) }

// String summarizes the plan for diagnostics.
func (p *KeyframePlan) String() string {
	return fmt.Sprintf("keyframe plan %s source=%s kind=%s gen=%d cycle=%d state=%s seq=%d merged=%d due=%v",
		p.token, p.sourceName, p.kind, p.generation, p.cycleID, p.state, p.sequence, p.mergedRequests, p.sendDue)
}

// KeyframeStatus is the observable state of a source at a given time.
type KeyframeStatus struct {
	// Name is the configured source name.
	Name string
	// Kind is PLI or FIR.
	Kind KeyframeFeedbackKind
	// State is the current phase (merged / pending-send / waiting / timed-out
	// / idle).
	State KeyframeState
	// Generation is the source's current subscription generation.
	Generation uint64
	// CycleID is the current cycle number, zero when no cycle is open.
	CycleID uint64
	// HasPlan reports whether a cycle with a plan is currently open.
	HasPlan bool
	// MergedRequests is the number of request arrivals in the current cycle.
	MergedRequests int
	// Requesters are the sorted subscriber identities merged into the cycle.
	Requesters []string
	// PlanToken is the current plan token (zero when HasPlan is false).
	PlanToken KeyframePlanToken
	// FIRSequence is the current cycle's FIR sequence (zero for PLI).
	FIRSequence uint8
	// SendCommits is the number of successful send submissions in the cycle.
	SendCommits int
	// SendFailures is the number of failed send submissions in the cycle.
	SendFailures int
	// SendDue reports whether the current plan is ready to be sent now.
	SendDue bool
	// CreatedAt is the cycle start time.
	CreatedAt time.Time
	// LastSendAt is the last successful commit time.
	LastSendAt time.Time
	// NextResendAt is the earliest cooldown resend time.
	NextResendAt time.Time
	// Deadline is the cycle timeout deadline.
	Deadline time.Time
}

type firSSRCPair struct {
	feedback uint32
	media    uint32
}

// KeyframeMerger coalesces keyframe requests for any number of sources. All
// state lives in memory; the caller owns the actual RTCP transport and is
// responsible for sending the bytes returned by KeyframePlan.Bytes.
//
// A merger is safe for concurrent use, but callers normally drive it from a
// single goroutine with a monotonic clock they supply on every call.
type KeyframeMerger struct {
	mu      sync.Mutex
	sources map[string]*KeyframeSource
	// firSequences holds the next FIR sequence to assign per
	// (feedback sender SSRC, media source SSRC) pair.
	firSequences map[firSSRCPair]uint8

	tokenIDs atomic.Uint64
	cycleIDs atomic.Uint64
}

// NewKeyframeMerger creates an empty merger. Sources are added with
// AddSource.
func NewKeyframeMerger() *KeyframeMerger {
	return &KeyframeMerger{
		sources:      make(map[string]*KeyframeSource),
		firSequences: make(map[firSSRCPair]uint8),
	}
}

// AddSource registers a source configured with PLI or FIR. The returned handle
// is used to feed requests and report outcomes. Sources are fully isolated:
// one source's cycles, tokens and time base never affect another source.
func (m *KeyframeMerger) AddSource(cfg KeyframeSourceConfig) (*KeyframeSource, error) {
	if cfg.Name == "" {
		return nil, fmt.Errorf("%w: Name is required", ErrKeyframeInvalidConfig)
	}
	if cfg.Kind != KeyframePLI && cfg.Kind != KeyframeFIR {
		return nil, fmt.Errorf("%w: unknown feedback kind %d", ErrKeyframeInvalidConfig, cfg.Kind)
	}
	if cfg.MaxWait <= 0 {
		return nil, fmt.Errorf("%w: MaxWait must be positive for source %q", ErrKeyframeInvalidConfig, cfg.Name)
	}
	if cfg.MinResendInterval < 0 {
		return nil, fmt.Errorf("%w: MinResendInterval must be non-negative for source %q", ErrKeyframeInvalidConfig, cfg.Name)
	}

	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.sources[cfg.Name]; exists {
		return nil, fmt.Errorf("%w: source %q already registered", ErrKeyframeInvalidConfig, cfg.Name)
	}

	s := &KeyframeSource{
		cfg:        cfg,
		merger:     m,
		generation: cfg.Generation,
	}
	m.sources[cfg.Name] = s
	return s, nil
}

// Source returns the previously registered source handle by name.
func (m *KeyframeMerger) Source(name string) (*KeyframeSource, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	s, ok := m.sources[name]
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrKeyframeUnknownSource, name)
	}
	return s, nil
}

// SourceNames returns all registered source names sorted lexicographically.
func (m *KeyframeMerger) SourceNames() []string {
	m.mu.Lock()
	names := make([]string, 0, len(m.sources))
	for name := range m.sources {
		names = append(names, name)
	}
	m.mu.Unlock()
	sort.Strings(names)
	return names
}

// Tick advances every source to the supplied monotonic time and returns their
// status snapshots. It is a convenience for an upper-layer event loop; the
// per-source methods also perform timeout evaluation lazily.
func (m *KeyframeMerger) Tick(now time.Time) ([]KeyframeStatus, error) {
	var statuses []KeyframeStatus
	for _, name := range m.SourceNames() {
		s, err := m.Source(name)
		if err != nil {
			return nil, err
		}
		status, err := s.Status(now)
		if err != nil {
			return nil, err
		}
		statuses = append(statuses, status)
	}
	return statuses, nil
}

// nextFIRSequenceLocked assigns the FIR sequence for a new cycle of cfg's SSRC
// pair. The first cycle uses the configured initial value; every later cycle
// advances by one with uint8 wrap-around. The counter is kept on the SSRC pair
// and is therefore not reset by a subscription generation change. The caller
// must hold m.mu.
func (m *KeyframeMerger) nextFIRSequenceLocked(cfg KeyframeSourceConfig) uint8 {
	pair := firSSRCPair{feedback: cfg.FeedbackSSRC, media: cfg.MediaSSRC}
	seq, ok := m.firSequences[pair]
	if !ok {
		seq = cfg.FIRInitialSequence
		m.firSequences[pair] = seq
	}
	m.firSequences[pair] = seq + 1 //nolint:gosec // uint8 wrap is the intended FIR sequence arithmetic
	return seq
}

// KeyframeSource is the handle for one configured source. All methods are
// safe for concurrent use.
type KeyframeSource struct {
	cfg        KeyframeSourceConfig
	merger     *KeyframeMerger
	mu         sync.Mutex
	lastTime   time.Time
	generation uint64
	cycle      *keyframeCycle
}

// Config returns a copy of the source configuration.
func (s *KeyframeSource) Config() KeyframeSourceConfig { return s.cfg }

// Generation returns the source's current subscription generation.
func (s *KeyframeSource) Generation() uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.generation
}

// acceptTimeLocked enforces monotonic caller clocks. The caller must hold
// s.mu.
func (s *KeyframeSource) acceptTimeLocked(now time.Time) error {
	if !s.lastTime.IsZero() && now.Before(s.lastTime) {
		return fmt.Errorf("%w: timestamp %s is before last accepted %s",
			ErrKeyframeTimeReversed, now.Format(time.RFC3339Nano), s.lastTime.Format(time.RFC3339Nano))
	}
	s.lastTime = now
	return nil
}

// expireLocked closes the current cycle as timed out once its deadline has
// passed. The caller must hold s.mu.
func (s *KeyframeSource) expireLocked(now time.Time) {
	c := s.cycle
	if c == nil || c.phase == KeyframeStateTimedOut || c.deadline.IsZero() {
		return
	}
	if !now.Before(c.deadline) {
		c.phase = KeyframeStateTimedOut
	}
}

// newCycleLocked starts a fresh cycle for the source's current generation and
// builds its one plan. The caller must hold s.mu.
func (s *KeyframeSource) newCycleLocked(now time.Time) (*keyframeCycle, error) {
	c := &keyframeCycle{
		id:         s.merger.cycleIDs.Add(1),
		generation: s.generation,
		token:      KeyframePlanToken{id: s.merger.tokenIDs.Add(1)},
		phase:      KeyframeStateMerged,
		requesters: make(map[string]struct{}),
		createdAt:  now,
		deadline:   now.Add(s.cfg.MaxWait),
	}

	if s.cfg.Kind == KeyframeFIR {
		s.merger.mu.Lock()
		c.sequence = s.merger.nextFIRSequenceLocked(s.cfg)
		s.merger.mu.Unlock()
	}

	packet, raw, err := buildKeyframePacket(s.cfg, c.sequence)
	if err != nil {
		return nil, err
	}
	c.packet = packet
	c.raw = raw
	return c, nil
}

// Request records a keyframe request from requesterID (typically a subscriber
// id) at time now. Requests with the same source and subscription generation
// merge into the single current plan: the first request starts the cycle,
// later requests only join it. The returned snapshot is the current plan.
func (s *KeyframeSource) Request(requesterID string, now time.Time) (*KeyframePlan, error) {
	if requesterID == "" {
		return nil, ErrKeyframeEmptyRequester
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return nil, err
	}
	s.expireLocked(now)

	if s.cycle == nil || s.cycle.phase == KeyframeStateTimedOut {
		c, err := s.newCycleLocked(now)
		if err != nil {
			return nil, err
		}
		s.cycle = c
	}

	c := s.cycle
	c.requesters[requesterID] = struct{}{}
	c.requestHits++
	return c.snapshot(now, s.cfg), nil
}

// Plan returns a repeatable snapshot of the current plan without consuming
// requests or advancing the cooldown. It returns nil, nil when the source has
// no open cycle.
func (s *KeyframeSource) Plan(now time.Time) (*KeyframePlan, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return nil, err
	}
	s.expireLocked(now)
	if s.cycle == nil {
		return nil, nil
	}
	return s.cycle.snapshot(now, s.cfg), nil
}

// Status returns the observable state of the source at time now.
func (s *KeyframeSource) Status(now time.Time) (KeyframeStatus, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return KeyframeStatus{}, err
	}
	s.expireLocked(now)
	if s.cycle == nil {
		return KeyframeStatus{
			Name:       s.cfg.Name,
			Kind:       s.cfg.Kind,
			State:      KeyframeStateIdle,
			Generation: s.generation,
		}, nil
	}
	return s.cycle.statusSnapshot(now, s.cfg), nil
}

// CommitSend reports that the upper layer successfully submitted the plan's
// bytes to RTCP transport. Only a successful commit starts/resets the
// resend cooldown and moves the cycle into the waiting-for-keyframe phase.
// The token must identify the current cycle's plan; an old plan's token is
// rejected.
func (s *KeyframeSource) CommitSend(token KeyframePlanToken, now time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return err
	}
	s.expireLocked(now)

	c := s.cycle
	if c == nil || c.token != token || c.phase == KeyframeStateTimedOut {
		return fmt.Errorf("%w: %s", ErrKeyframeStalePlan, token)
	}

	c.sendCommits++
	c.lastSendAt = now
	if c.firstSendAt.IsZero() {
		c.firstSendAt = now
	}
	c.phase = KeyframeStateWaitingKeyframe
	return nil
}

// ReportSendFailure reports that the upper layer failed to submit the plan's
// bytes. The plan stays current and send-due for an immediate retry; the
// cooldown is not advanced and the FIR sequence is unchanged.
func (s *KeyframeSource) ReportSendFailure(token KeyframePlanToken, now time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return err
	}
	s.expireLocked(now)

	c := s.cycle
	if c == nil || c.token != token || c.phase == KeyframeStateTimedOut {
		return fmt.Errorf("%w: %s", ErrKeyframeStalePlan, token)
	}

	c.sendFailures++
	c.phase = KeyframeStatePendingSend
	return nil
}

// ConfirmKeyframe tells the merger that the source produced a new keyframe
// belonging to the source's current subscription generation at time now. It
// ends the current cycle; subsequent requests start a new cycle. A
// confirmation for an older generation (or after timeout/completion) is
// rejected.
func (s *KeyframeSource) ConfirmKeyframe(generation uint64, now time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return err
	}
	s.expireLocked(now)

	c := s.cycle
	if c == nil || c.phase == KeyframeStateTimedOut {
		return fmt.Errorf("%w: source %q has no open cycle", ErrKeyframeNoCycle, s.cfg.Name)
	}
	if c.generation != generation || s.generation != generation {
		return fmt.Errorf("%w: confirmed generation %d, current generation %d",
			ErrKeyframeGenerationMismatch, generation, s.generation)
	}

	s.cycle = nil
	return nil
}

// UpdateGeneration changes the source's subscription generation. The active
// cycle of the previous generation (if any) is ended and its plan token is
// invalidated, so a late send result for the old plan cannot acknowledge the
// new generation's requests. The FIR sequence counter for the SSRC pair is
// not reset.
func (s *KeyframeSource) UpdateGeneration(generation uint64, now time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return err
	}
	if generation == s.generation {
		return nil
	}
	s.cycle = nil
	s.generation = generation
	return nil
}

// Revoke removes a subscriber's outstanding request from the current cycle.
// A disconnected subscriber never blocks the other merged requests. If every
// requester has withdrawn and the plan has not had a successful send
// committed yet, the unsent plan is cancelled. A plan already handed off and
// committed stays alive until its keyframe confirmation or timeout.
func (s *KeyframeSource) Revoke(requesterID string, now time.Time) error {
	if requesterID == "" {
		return ErrKeyframeEmptyRequester
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.acceptTimeLocked(now); err != nil {
		return err
	}
	s.expireLocked(now)

	c := s.cycle
	if c == nil {
		return fmt.Errorf("%w: source %q", ErrKeyframeNoCycle, s.cfg.Name)
	}
	if _, ok := c.requesters[requesterID]; !ok {
		return fmt.Errorf("%w: %q", ErrKeyframeUnknownRequester, requesterID)
	}

	delete(c.requesters, requesterID)
	if len(c.requesters) == 0 && c.firstSendAt.IsZero() {
		// All requesters withdrew before the plan was successfully sent:
		// cancel the not-yet-sent plan.
		s.cycle = nil
	}
	return nil
}

// keyframeCycle is the internal mutable state of one coalesced plan.
type keyframeCycle struct {
	id         uint64
	generation uint64
	token      KeyframePlanToken
	phase      KeyframeState
	sequence   uint8

	requesters   map[string]struct{}
	requestHits  int
	sendCommits  int
	sendFailures int

	createdAt   time.Time
	firstSendAt time.Time
	lastSendAt  time.Time
	deadline    time.Time

	packet Packet
	raw    []byte
}

// displayState derives the state shown to callers at now from the event-driven
// phase and the cooldown.
func (c *keyframeCycle) displayState(now time.Time, minResend time.Duration) KeyframeState {
	switch c.phase {
	case KeyframeStateTimedOut:
		return KeyframeStateTimedOut
	case KeyframeStateMerged:
		return KeyframeStateMerged
	case KeyframeStatePendingSend:
		return KeyframeStatePendingSend
	case KeyframeStateWaitingKeyframe:
		if minResend > 0 && now.Before(c.lastSendAt.Add(minResend)) {
			return KeyframeStateWaitingKeyframe
		}
		return KeyframeStatePendingSend
	default:
		return KeyframeStateIdle
	}
}

// sendDue reports whether the plan is due for an upper-layer send at now.
func (c *keyframeCycle) sendDue(now time.Time, minResend time.Duration) bool {
	switch c.phase {
	case KeyframeStateMerged, KeyframeStatePendingSend:
		return true
	case KeyframeStateWaitingKeyframe:
		return minResend == 0 || !now.Before(c.lastSendAt.Add(minResend))
	case KeyframeStateTimedOut:
		return false
	default:
		return false
	}
}

func (c *keyframeCycle) sortedRequesters() []string {
	requesters := make([]string, 0, len(c.requesters))
	for id := range c.requesters {
		requesters = append(requesters, id)
	}
	sort.Strings(requesters)
	return requesters
}

func (c *keyframeCycle) snapshot(now time.Time, cfg KeyframeSourceConfig) *KeyframePlan {
	state := c.displayState(now, cfg.MinResendInterval)
	var nextResend time.Time
	if c.phase == KeyframeStateWaitingKeyframe && !c.lastSendAt.IsZero() {
		nextResend = c.lastSendAt.Add(cfg.MinResendInterval)
	}
	return &KeyframePlan{
		token:          c.token,
		sourceName:     cfg.Name,
		kind:           cfg.Kind,
		generation:     c.generation,
		cycleID:        c.id,
		state:          state,
		sequence:       c.sequence,
		mergedRequests: c.requestHits,
		requesters:     c.sortedRequesters(),
		sendCommits:    c.sendCommits,
		sendFailures:   c.sendFailures,
		createdAt:      c.createdAt,
		lastSendAt:     c.lastSendAt,
		nextResend:     nextResend,
		deadline:       c.deadline,
		sendDue:        c.sendDue(now, cfg.MinResendInterval),
		packet:         c.packet,
		raw:            c.raw,
	}
}

func (c *keyframeCycle) statusSnapshot(now time.Time, cfg KeyframeSourceConfig) KeyframeStatus {
	state := c.displayState(now, cfg.MinResendInterval)
	var nextResend time.Time
	if c.phase == KeyframeStateWaitingKeyframe && !c.lastSendAt.IsZero() {
		nextResend = c.lastSendAt.Add(cfg.MinResendInterval)
	}
	return KeyframeStatus{
		Name:           cfg.Name,
		Kind:           cfg.Kind,
		State:          state,
		Generation:     c.generation,
		CycleID:        c.id,
		HasPlan:        true,
		MergedRequests: c.requestHits,
		Requesters:     c.sortedRequesters(),
		PlanToken:      c.token,
		FIRSequence:    c.sequence,
		SendCommits:    c.sendCommits,
		SendFailures:   c.sendFailures,
		SendDue:        c.sendDue(now, cfg.MinResendInterval),
		CreatedAt:      c.createdAt,
		LastSendAt:     c.lastSendAt,
		NextResendAt:   nextResend,
		Deadline:       c.deadline,
	}
}

// buildKeyframePacket encodes the plan's RTCP packet with the Pion codec.
// For PLI the media SSRC goes into PictureLossIndication.MediaSSRC; for FIR
// it goes into the FIR entry (with the cycle sequence), while the packet's
// common media SSRC field carries the same source SSRC as on real wires.
func buildKeyframePacket(cfg KeyframeSourceConfig, sequence uint8) (Packet, []byte, error) {
	switch cfg.Kind {
	case KeyframePLI:
		p := &PictureLossIndication{
			SenderSSRC: cfg.FeedbackSSRC,
			MediaSSRC:  cfg.MediaSSRC,
		}
		raw, err := p.Marshal()
		if err != nil {
			return nil, nil, err
		}
		return p, raw, nil

	case KeyframeFIR:
		p := &FullIntraRequest{
			SenderSSRC: cfg.FeedbackSSRC,
			MediaSSRC:  cfg.MediaSSRC,
			FIR: []FIREntry{{
				SSRC:           cfg.MediaSSRC,
				SequenceNumber: sequence,
			}},
		}
		raw, err := p.Marshal()
		if err != nil {
			return nil, nil, err
		}
		return p, raw, nil

	default:
		return nil, nil, fmt.Errorf("%w: unknown feedback kind %d", ErrKeyframeInvalidConfig, cfg.Kind)
	}
}
