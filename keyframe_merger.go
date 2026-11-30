// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtcp

import (
	"errors"
	"time"
)

// Errors returned by the keyframe request merger.
var (
	// ErrKeyframeClockWentBackwards is returned when a caller-supplied monotonic
	// timestamp is earlier than a timestamp handed to the merger before.
	ErrKeyframeClockWentBackwards = errors.New("rtcp: keyframe merger clock went backwards")
	// ErrKeyframeUnknownSource is returned when the referenced source has not
	// been configured.
	ErrKeyframeUnknownSource = errors.New("rtcp: keyframe merger unknown source")
	// ErrKeyframeUnknownPlan is returned when the plan token does not belong to
	// the source's current plan, for example because the source moved to a new
	// generation.
	ErrKeyframeUnknownPlan = errors.New("rtcp: keyframe merger unknown plan token")
)

// KeyframeRequestKind selects the RTCP feedback message used for a source.
type KeyframeRequestKind int

const (
	// KeyframePLI requests keyframes with PictureLossIndication packets.
	KeyframePLI KeyframeRequestKind = iota
	// KeyframeFIR requests keyframes with FullIntraRequest packets.
	KeyframeFIR
)

// String returns the RTCP short name of the request kind.
func (k KeyframeRequestKind) String() string {
	switch k {
	case KeyframePLI:
		return "PLI"
	case KeyframeFIR:
		return "FIR"
	default:
		return "Unknown"
	}
}

// Lifecycle states of a keyframe request cycle, as exposed by KeyframeStatus.
const (
	// KeyframeStateIdle has no request cycle for the source.
	KeyframeStateIdle = "idle"
	// KeyframeStateMerged holds requests merged into the current cycle while its
	// packet is still held back by the retransmit cooldown.
	KeyframeStateMerged = "merged"
	// KeyframeStatePending has a packet plan waiting to be taken by the upper layer.
	KeyframeStatePending = "pending"
	// KeyframeStateWaiting waits for the encoder to emit the requested keyframe
	// after a packet was handed to the upper layer.
	KeyframeStateWaiting = "waiting"
	// KeyframeStateTimedOut is a finished cycle whose maximum wait elapsed
	// without a confirmed keyframe.
	KeyframeStateTimedOut = "timed-out"
)

// KeyframeSourceConfig configures keyframe request handling for one media source.
type KeyframeSourceConfig struct {
	// Kind selects PLI or FIR packets for this source.
	Kind KeyframeRequestKind
	// MediaSSRC is the SSRC of the media stream that must produce a keyframe.
	MediaSSRC uint32
	// SenderSSRC is the SSRC of the local feedback sender.
	SenderSSRC uint32
	// InitialFIRSequenceNumber is the command number carried by the first FIR
	// cycle of an (sender SSRC, media SSRC) pair. Every later cycle advances it
	// by one modulo 256. Ignored for PLI sources.
	InitialFIRSequenceNumber uint8
	// MinRetransmitInterval is the cooldown applied after a successful send;
	// retransmissions stay unsendable until it elapses.
	MinRetransmitInterval time.Duration
	// MaxWait bounds one request cycle. The cycle times out when no keyframe is
	// confirmed within MaxWait of the first request.
	MaxWait time.Duration
}

// KeyframePlan is a sendable, merged keyframe request for one source and
// generation. The same plan is returned by repeated queries until it is sent,
// revoked or invalidated by a generation change.
type KeyframePlan struct {
	// Token identifies this plan within its source. Tokens are opaque to the
	// caller; a success notification carrying a stale token cannot confirm a
	// request from a newer generation or source.
	Token uint64
	// Kind is the packet type carried by Packet.
	Kind KeyframeRequestKind
	// Packet is the ready-to-marshal RTCP packet. For PLI it is a
	// *PictureLossIndication, for FIR a *FullIntraRequest.
	Packet Packet
	// MediaSSRC is the SSRC of the media source the request addresses.
	MediaSSRC uint32
	// SenderSSRC is the SSRC used as feedback sender.
	SenderSSRC uint32
	// Generation is the subscription generation the plan belongs to.
	Generation uint64
	// ReadyAt is the earliest monotonic time at which the packet may be sent.
	// It equals the cycle start when no cooldown applies.
	ReadyAt time.Time
	// Deadline is the time at which the cycle expires unless a keyframe arrives.
	Deadline time.Time
	// Attempts counts the packet attempts of the cycle, 1 for the first plan.
	Attempts int
}

// Sendable reports whether the plan may be handed to the transport at now.
func (p KeyframePlan) Sendable(now time.Time) bool {
	return !p.ReadyAt.After(now)
}

// KeyframeStatus is a point-in-time snapshot of one source.
type KeyframeStatus struct {
	// SourceID is the source the snapshot describes.
	SourceID string
	// State is one of the KeyframeState* constants.
	State string
	// Generation is the subscription generation of the current cycle.
	Generation uint64
	// WaitingSince is when the first request of the current cycle arrived.
	WaitingSince time.Time
	// Plan is the current plan while the state is merged or pending.
	Plan *KeyframePlan
	// MergedRequests is the number of requesters currently merged into the
	// active cycle. Disconnected requesters do not block other requests.
	MergedRequests int
	// PendingPlans is 1 while a plan can be queried for sending, otherwise 0.
	// At most one pending plan exists per source at any time.
	PendingPlans int
	// NextReadyAt is the cooldown boundary when the held or retransmitted
	// packet becomes sendable.
	NextReadyAt time.Time
	// NextDeadline is when the current cycle expires.
	NextDeadline time.Time
}

type keyframeCycleState int

const (
	cycleIdle keyframeCycleState = iota
	cycleMerged
	cyclePending
	cycleWaiting
	cycleTimedOut
)

type keyframeSource struct {
	config KeyframeSourceConfig

	state      keyframeCycleState
	generation uint64
	startedAt  time.Time
	deadline   time.Time
	requesters map[string]struct{}

	// plan is the single plan object of the cycle. It is queryable in merged
	// and pending states, and retained (but not queryable) while waiting so the
	// retransmit can build on it.
	plan *KeyframePlan
	// token mirrors plan.Token and is cleared together with the plan so stale
	// success notifications are rejected.
	token uint64
	// firSequence is the FIR command number assigned to the current cycle;
	// retransmissions reuse it.
	firSequence uint8
	// cooldownUntil is the earliest time of the next sendable packet.
	cooldownUntil time.Time
}

// KeyframeMerger coalesces keyframe requests (PLI or FIR) per media source.
// It keeps requests in memory and produces packet plans; the actual sending,
// including transport timing, stays the responsibility of the caller.
//
// All time values are supplied by the caller and must come from one monotonic
// clock. Timestamps must never move backwards.
type KeyframeMerger struct {
	sources map[string]*keyframeSource
	// FIR command sequence numbers are maintained per (sender SSRC, media SSRC)
	// pair, so a generation change that keeps both SSRCs does not reset them.
	firSequence map[firSSRCPair]uint8
	now         time.Time
	nextToken   uint64
}

type firSSRCPair struct {
	senderSSRC uint32
	mediaSSRC  uint32
}

// NewKeyframeMerger creates an empty merger. The first timestamp passed to any
// of its methods establishes the monotonic clock origin.
func NewKeyframeMerger() *KeyframeMerger {
	return &KeyframeMerger{
		sources:     make(map[string]*keyframeSource),
		firSequence: make(map[firSSRCPair]uint8),
	}
}

// ConfigureSource registers or replaces the configuration of one media source.
// A replacement keeps no request state: unsent plans and ongoing cycles of the
// previous configuration are discarded. The initial FIR sequence number only
// seeds an (sender SSRC, media SSRC) pair that has not been seen before.
func (m *KeyframeMerger) ConfigureSource(sourceID string, config KeyframeSourceConfig) error {
	if sourceID == "" {
		return errors.New("rtcp: keyframe merger source id must not be empty")
	}
	if config.MinRetransmitInterval < 0 || config.MaxWait < 0 {
		return errors.New("rtcp: keyframe merger durations must not be negative")
	}
	pair := firSSRCPair{config.SenderSSRC, config.MediaSSRC}
	if _, exists := m.firSequence[pair]; !exists {
		m.firSequence[pair] = config.InitialFIRSequenceNumber
	}
	m.sources[sourceID] = &keyframeSource{
		config:     config,
		requesters: make(map[string]struct{}),
	}

	return nil
}

func (m *KeyframeMerger) checkClock(now time.Time) error {
	if now.Before(m.now) {
		return ErrKeyframeClockWentBackwards
	}
	m.now = now

	return nil
}

func (m *KeyframeMerger) source(sourceID string) (*keyframeSource, error) {
	s, ok := m.sources[sourceID]
	if !ok {
		return nil, ErrKeyframeUnknownSource
	}

	return s, nil
}

// Request records a keyframe request from requesterID for sourceID at the
// given generation. Repeated requests with the same source and generation merge
// into the waiting cycle; the first one starts the cycle and its MaxWait timer.
// A new generation, or a request after a timeout, starts a fresh cycle and
// invalidates every previous plan of the source.
func (m *KeyframeMerger) Request(sourceID, requesterID string, generation uint64, now time.Time) error {
	if err := m.checkClock(now); err != nil {
		return err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return err
	}
	if requesterID == "" {
		return errors.New("rtcp: keyframe merger requester id must not be empty")
	}

	switch s.state {
	case cycleMerged, cyclePending, cycleWaiting:
		if generation != s.generation {
			m.startCycle(s, generation, now)
		}
	default: // idle or timed-out: later requests open a new cycle
		m.startCycle(s, generation, now)
	}
	s.requesters[requesterID] = struct{}{}

	return nil
}

// Revoke removes a requester's request. It never affects other subscribers on
// the same source. When every requester of a cycle revokes, a plan that has not
// been sent yet is cancelled; a cycle already waiting for a keyframe keeps
// waiting until it is confirmed or times out.
func (m *KeyframeMerger) Revoke(sourceID, requesterID string, now time.Time) error {
	if err := m.checkClock(now); err != nil {
		return err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return err
	}
	delete(s.requesters, requesterID)
	if len(s.requesters) == 0 {
		switch s.state {
		case cycleMerged, cyclePending:
			s.resetCycle()
		}
	}

	return nil
}

// startCycle begins a fresh request cycle. A FIR source advances its per-SSRC
// pair command number once; retransmissions of this cycle reuse it.
func (m *KeyframeMerger) startCycle(s *keyframeSource, generation uint64, now time.Time) {
	cfg := s.config
	s.generation = generation
	s.startedAt = now
	s.deadline = now.Add(cfg.MaxWait)
	s.requesters = make(map[string]struct{})
	s.plan = nil
	s.token = 0

	if cfg.Kind == KeyframeFIR {
		pair := firSSRCPair{cfg.SenderSSRC, cfg.MediaSSRC}
		// The cycle takes the current counter value (the caller-supplied
		// initial value for the first cycle), then the stored counter advances
		// once for the next cycle; uint8 wraps from 255 to 0.
		seq := m.firSequence[pair]
		s.firSequence = seq
		m.firSequence[pair] = seq + 1
	}

	readyAt := now
	if s.cooldownUntil.After(now) {
		readyAt = s.cooldownUntil
	}
	m.nextToken++
	s.plan = m.buildPlan(s, generation, readyAt, s.deadline, 1)
	s.token = s.plan.Token
	if readyAt.After(now) {
		s.state = cycleMerged
	} else {
		s.state = cyclePending
	}
}

// buildPlan constructs a plan and its RTCP packet. The FIR media SSRC is carried
// inside the request entry while its packet-level media SSRC stays zero; a PLI
// carries its media SSRC in the PLI media SSRC field.
func (m *KeyframeMerger) buildPlan(s *keyframeSource, generation uint64, readyAt, deadline time.Time, attempts int) *KeyframePlan {
	cfg := s.config
	plan := &KeyframePlan{
		Token:      m.nextToken,
		Kind:       cfg.Kind,
		MediaSSRC:  cfg.MediaSSRC,
		SenderSSRC: cfg.SenderSSRC,
		Generation: generation,
		ReadyAt:    readyAt,
		Deadline:   deadline,
		Attempts:   attempts,
	}
	switch cfg.Kind {
	case KeyframeFIR:
		plan.Packet = &FullIntraRequest{
			SenderSSRC: cfg.SenderSSRC,
			MediaSSRC:  0,
			FIR: []FIREntry{{
				SSRC:           cfg.MediaSSRC,
				SequenceNumber: s.firSequence,
			}},
		}
	case KeyframePLI:
		plan.Packet = &PictureLossIndication{
			SenderSSRC: cfg.SenderSSRC,
			MediaSSRC:  cfg.MediaSSRC,
		}
	}

	return plan
}

// Plan returns the current plan for a source. Repeated queries return the same
// plan and do not advance the cooldown or consume any request. The boolean is
// false while the source is idle, waiting for a keyframe or timed out.
func (m *KeyframeMerger) Plan(sourceID string, now time.Time) (KeyframePlan, bool, error) {
	if err := m.checkClock(now); err != nil {
		return KeyframePlan{}, false, err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return KeyframePlan{}, false, err
	}
	if s.plan == nil || (s.state != cycleMerged && s.state != cyclePending) {
		return KeyframePlan{}, false, nil
	}

	return *s.plan, true, nil
}

// SendResult tells the merger whether a queried plan was delivered to the
// transport.
type SendResult int

const (
	// SendFailed means the packet was not delivered. The unchanged plan stays
	// pending and can be retried without touching the cooldown or consuming the
	// request.
	SendFailed SendResult = iota
	// SendSubmitted means the upper layer accepted the packet for sending. Only
	// then does the cooldown start and the cycle begin waiting for a keyframe.
	SendSubmitted
)

// SubmitSend reports the outcome of sending the plan identified by token. A
// token that no longer belongs to the source's current plan is rejected so a
// stale success cannot confirm a request after a source or generation change.
func (m *KeyframeMerger) SubmitSend(sourceID string, token uint64, result SendResult, now time.Time) error {
	if err := m.checkClock(now); err != nil {
		return err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return err
	}
	if s.plan == nil || token != s.token || (s.state != cycleMerged && s.state != cyclePending) {
		return ErrKeyframeUnknownPlan
	}
	if result == SendFailed {
		// The plan stays pending; nothing is consumed and no cooldown starts.
		return nil
	}
	if !s.plan.Sendable(now) {
		return errors.New("rtcp: keyframe merger plan is held back by the cooldown")
	}
	s.state = cycleWaiting
	s.cooldownUntil = now.Add(s.config.MinRetransmitInterval)

	return nil
}

// NotifyKeyframe tells the merger that a keyframe for the source at generation
// was observed. A keyframe belonging to an older generation is ignored, so a
// late keyframe cannot close the current cycle. A matching keyframe finishes the
// cycle and allows later requests to open a new one.
func (m *KeyframeMerger) NotifyKeyframe(sourceID string, generation uint64, now time.Time) error {
	if err := m.checkClock(now); err != nil {
		return err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return err
	}
	switch s.state {
	case cycleMerged, cyclePending, cycleWaiting:
	default:
		return nil
	}
	if generation != s.generation {
		return nil
	}
	s.resetCycle()

	return nil
}

// Tick advances all cycles to now, expiring cycles whose MaxWait elapsed and
// releasing cooldown-held packets. It returns the IDs of sources that just
// timed out.
func (m *KeyframeMerger) Tick(now time.Time) ([]string, error) {
	if err := m.checkClock(now); err != nil {
		return nil, err
	}
	timedOut := make([]string, 0)
	for id, s := range m.sources {
		switch s.state {
		case cycleIdle, cycleTimedOut:
			continue
		}
		if !now.Before(s.deadline) {
			// The cycle is over; its retransmit cooldown must not leak into
			// the next one.
			s.state = cycleTimedOut
			s.plan = nil
			s.token = 0
			s.cooldownUntil = time.Time{}
			timedOut = append(timedOut, id)

			continue
		}
		switch s.state {
		case cycleMerged:
			if !s.plan.ReadyAt.After(now) {
				s.state = cyclePending
			}
		case cycleWaiting:
			// The cooldown gates the retransmission; the FIR number of the
			// cycle is reused, PLI plans carry no number at all. A cycle whose
			// requesters all disconnected keeps waiting for the keyframe or
			// timeout but never mints another unsent plan.
			if len(s.requesters) > 0 && !now.Before(s.cooldownUntil) {
				m.nextToken++
				s.plan = m.buildPlan(s, s.generation, now, s.deadline, s.plan.Attempts+1)
				s.token = s.plan.Token
				s.state = cyclePending
			}
		}
	}

	return timedOut, nil
}

func (s *keyframeSource) resetCycle() {
	s.state = cycleIdle
	s.plan = nil
	s.token = 0
	s.cooldownUntil = time.Time{}
	s.requesters = make(map[string]struct{})
	s.startedAt = time.Time{}
	s.deadline = time.Time{}
}

// Status returns a snapshot of one source.
func (m *KeyframeMerger) Status(sourceID string, now time.Time) (KeyframeStatus, error) {
	if err := m.checkClock(now); err != nil {
		return KeyframeStatus{}, err
	}
	s, err := m.source(sourceID)
	if err != nil {
		return KeyframeStatus{}, err
	}
	status := KeyframeStatus{
		SourceID:       sourceID,
		Generation:     s.generation,
		WaitingSince:   s.startedAt,
		MergedRequests: len(s.requesters),
	}
	switch s.state {
	case cycleMerged:
		status.State = KeyframeStateMerged
	case cyclePending:
		status.State = KeyframeStatePending
	case cycleWaiting:
		status.State = KeyframeStateWaiting
	case cycleTimedOut:
		status.State = KeyframeStateTimedOut
	default:
		status.State = KeyframeStateIdle
	}
	if s.plan != nil {
		plan := *s.plan
		status.Plan = &plan
		status.PendingPlans = 1
		status.NextReadyAt = plan.ReadyAt
		status.NextDeadline = plan.Deadline
	}

	return status, nil
}

// FIRSequenceNumber reports the command sequence number that the next new FIR
// cycle for the (sender SSRC, media SSRC) pair will carry, together with
// whether the pair is known. It equals the configured initial value before the
// first cycle and advances once per completed cycle start. It is intended for
// tests and diagnostics.
func (m *KeyframeMerger) FIRSequenceNumber(senderSSRC, mediaSSRC uint32) (uint8, bool) {
	seq, ok := m.firSequence[firSSRCPair{senderSSRC, mediaSSRC}]

	return seq, ok
}
