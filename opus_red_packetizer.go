// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtp

import (
	"errors"
	"time"
)

// RFC 2198 RTP Payload for Redundant Audio Data encoding constants.
const (
	redPrimaryBit         = 0x80
	redBlockPTMask        = 0x7F
	redMaxBlockLength     = (1 << 10) - 1 // 10-bit block length field
	redMaxTimestampOffset = (1 << 14) - 1 // 14-bit timestamp offset field
	opusREDMaxRedundancy  = 2
)

var (
	// ErrOpusREDInvalidPayloadType is returned when the RED payload type and the
	// Opus payload type are equal or do not fit 7 bits.
	ErrOpusREDInvalidPayloadType = errors.New("opus RED: RED and Opus payload types must be different 7-bit values")
	// ErrOpusREDInvalidMTU is returned when the MTU cannot hold an RTP header.
	ErrOpusREDInvalidMTU = errors.New("opus RED: MTU is smaller than the RTP header")
	// ErrOpusREDEmptyPayload is returned when Packetize is called without an Opus frame.
	ErrOpusREDEmptyPayload = errors.New("opus RED: empty Opus payload is rejected in RED mode, use SkipSamples to advance the clock")
	// ErrOpusREDNonPositiveSamples is returned when the frame duration is zero.
	ErrOpusREDNonPositiveSamples = errors.New("opus RED: frame duration in timestamp ticks must be positive")
	// ErrOpusREDPayloadTooLarge is returned when a frame cannot be described by the 10-bit length field.
	ErrOpusREDPayloadTooLarge = errors.New("opus RED: Opus frame exceeds the 10-bit RED block length limit")
	// ErrOpusREDMTUExceeded is returned when even the primary-only RED packet does not fit the MTU.
	ErrOpusREDMTUExceeded = errors.New("opus RED: primary frame does not fit the configured MTU")
)

// opusREDCandidate is a previously sent Opus frame that may be re-sent as redundancy.
type opusREDCandidate struct {
	// payload is an owned copy of the Opus frame.
	payload []byte
	// position is the unwrapped (uint64) clock position the frame was sent at,
	// so offsets stay correct across 32-bit timestamp wraparounds and expired
	// frames can never resurrect after a full cycle.
	position uint64
	// generation tags the payload type/reset generation the frame belongs to.
	generation uint64
}

// OpusREDOption configures an OpusREDPacketizer.
type OpusREDOption func(*OpusREDPacketizer)

// WithOpusREDTimestamp sets the initial RTP timestamp.
func WithOpusREDTimestamp(timestamp uint32) OpusREDOption {
	return func(p *OpusREDPacketizer) {
		p.clock = uint64(timestamp)
	}
}

// WithOpusREDAbsSendTime enables the RFC 8285 absolute send time header extension.
func WithOpusREDAbsSendTime(extensionID int) OpusREDOption {
	return func(p *OpusREDPacketizer) {
		p.extensionNumbers.AbsSendTime = extensionID
	}
}

// OpusREDPacketizer wraps already encoded Opus frames in RFC 2198 RED payloads.
// Each input frame produces one RTP packet carrying the primary frame and, when
// the MTU allows, up to two complete older frames as redundancy. Plain Opus
// packetization is handled separately and is unchanged.
type OpusREDPacketizer struct {
	MTU              uint16
	redPT            uint8
	opusPT           uint8
	SSRC             uint32
	Sequencer        Sequencer
	ClockRate        uint32
	clock            uint64
	history          []opusREDCandidate // newest frame first, at most opusREDMaxRedundancy entries
	generation       uint64
	timegen          func() time.Time
	extensionNumbers struct {
		AbsSendTime int
	}
}

// NewOpusREDPacketizer creates a RED packetizer. The outer RTP header uses
// redPT while every RED block header uses opusPT; the two payload types must
// differ and both fit in 7 bits.
func NewOpusREDPacketizer(
	mtu uint16,
	redPT, opusPT uint8,
	ssrc uint32,
	sequencer Sequencer,
	clockRate uint32,
	options ...OpusREDOption,
) (*OpusREDPacketizer, error) {
	if err := validateOpusREDPayloadTypes(redPT, opusPT); err != nil {
		return nil, err
	}
	if mtu < 12 {
		return nil, ErrOpusREDInvalidMTU
	}

	p := &OpusREDPacketizer{
		MTU:        mtu,
		redPT:      redPT,
		opusPT:     opusPT,
		SSRC:       ssrc,
		Sequencer:  sequencer,
		ClockRate:  clockRate,
		generation: 1,
		timegen:    time.Now,
	}
	for _, option := range options {
		option(p)
	}

	return p, nil
}

func validateOpusREDPayloadTypes(redPT, opusPT uint8) error {
	if redPT > redBlockPTMask || opusPT > redBlockPTMask || redPT == opusPT {
		return ErrOpusREDInvalidPayloadType
	}

	return nil
}

// SetPayloadType replaces the RED and Opus payload types. Frames recorded under
// an older generation are dropped and never reused as redundancy afterwards.
func (p *OpusREDPacketizer) SetPayloadTypes(redPT, opusPT uint8) error {
	if err := validateOpusREDPayloadTypes(redPT, opusPT); err != nil {
		return err
	}
	p.redPT = redPT
	p.opusPT = opusPT
	p.history = nil
	p.generation++

	return nil
}

// Reset drops the frame history. No frame recorded before the reset is carried
// as redundancy afterwards.
func (p *OpusREDPacketizer) Reset() {
	p.history = nil
	p.generation++
}

// EnableAbsSendTime enables the absolute send time header extension.
func (p *OpusREDPacketizer) EnableAbsSendTime(extensionID int) {
	p.extensionNumbers.AbsSendTime = extensionID
}

// SkipSamples advances the RTP clock without emitting a packet.
func (p *OpusREDPacketizer) SkipSamples(skippedSamples uint32) {
	p.clock += uint64(skippedSamples)
}

// Packetize encodes one Opus frame into an RFC 2198 RED RTP packet. Redundancy
// candidates are considered from the newest frame to the oldest one but are
// written oldest first. A failure consumes neither a sequence number nor a
// timestamp tick and leaves the frame history untouched.
func (p *OpusREDPacketizer) Packetize(payload []byte, samples uint32) (*Packet, error) {
	if len(payload) == 0 {
		return nil, ErrOpusREDEmptyPayload
	}
	if samples == 0 {
		return nil, ErrOpusREDNonPositiveSamples
	}
	if len(payload) > redMaxBlockLength {
		return nil, ErrOpusREDPayloadTooLarge
	}

	// Own the bytes: the caller may reuse the input buffer for the next frame.
	frame := make([]byte, len(payload))
	copy(frame, payload)

	position := p.clock
	currentTimestamp := uint32(position)

	draft := &Packet{
		Header: Header{
			Version:     2,
			Marker:      true,
			PayloadType: p.redPT,
			Timestamp:   currentTimestamp,
			SSRC:        p.SSRC,
		},
	}
	if p.extensionNumbers.AbsSendTime != 0 {
		sendTime, err := NewAbsSendTimeExtension(p.timegen()).Marshal()
		if err != nil {
			return nil, err
		}
		if err := draft.SetExtension(uint8(p.extensionNumbers.AbsSendTime), sendTime); err != nil { // nolint: gosec // G115
			return nil, err
		}
	}

	// Primary-only RED first: if the primary frame itself does not fit, fail
	// before touching the sequencer, the clock or the history.
	accepted := make([]opusREDCandidate, 0, opusREDMaxRedundancy)
	draft.Payload = p.marshalREDPayload(accepted, frame)
	raw, err := draft.Marshal()
	if err != nil {
		return nil, err
	}
	if len(raw) > int(p.MTU) {
		return nil, ErrOpusREDMTUExceeded
	}

	// History is stored newest first; walk it newest -> oldest, skipping frames
	// that are stale, from another generation or too large for the remaining
	// MTU, and keep looking at older candidates.
	for _, candidate := range p.history {
		if len(accepted) == opusREDMaxRedundancy {
			break
		}
		if candidate.generation != p.generation {
			continue
		}
		elapsed := p.clock - candidate.position
		if elapsed == 0 || elapsed > redMaxTimestampOffset {
			continue
		}
		if len(candidate.payload) > redMaxBlockLength {
			continue
		}

		// Newly accepted candidate is older, so prepend to keep the wire
		// order oldest -> newest.
		trial := make([]opusREDCandidate, 0, len(accepted)+1)
		trial = append(trial, candidate)
		trial = append(trial, accepted...)

		trialPayload := p.marshalREDPayload(trial, frame)
		trialPacket := &Packet{Header: draft.Header, Payload: trialPayload}
		trialRaw, marshalErr := trialPacket.Marshal()
		if marshalErr != nil {
			continue
		}
		if len(trialRaw) > int(p.MTU) {
			// Candidate does not fit: skip it but keep evaluating older frames.
			continue
		}
		accepted = trial
		draft.Payload = trialPayload
	}

	// Success: only now consume a sequence number and advance the clock.
	draft.SequenceNumber = p.Sequencer.NextSequenceNumber()

	nextHistory := make([]opusREDCandidate, 0, opusREDMaxRedundancy+1)
	nextHistory = append(nextHistory, opusREDCandidate{
		payload:    frame,
		position:   position,
		generation: p.generation,
	})
	for _, candidate := range p.history {
		if len(nextHistory) == opusREDMaxRedundancy+1 {
			break
		}
		nextHistory = append(nextHistory, candidate)
	}
	p.history = nextHistory
	p.clock += uint64(samples)

	return draft, nil
}

// marshalREDPayload builds an RFC 2198 payload. Redundant blocks are given
// oldest -> newest; the primary frame header and data come last.
func (p *OpusREDPacketizer) marshalREDPayload(redundant []opusREDCandidate, primary []byte) []byte {
	payloadSize := 1 + len(primary)
	for i := range redundant {
		payloadSize += 4 + len(redundant[i].payload)
	}
	out := make([]byte, 0, payloadSize)

	for _, block := range redundant {
		offset := p.clock - block.position
		length := len(block.payload)
		out = append(out,
			p.opusPT&redBlockPTMask,
			byte(offset>>6),                               // nolint: gosec // G115
			byte((offset&0x3F)<<2)|byte((length>>8)&0x03), // nolint: gosec // G115
			byte(length),                                  // nolint: gosec // G115
		)
	}
	out = append(out, redPrimaryBit|(p.opusPT&redBlockPTMask))

	for _, block := range redundant {
		out = append(out, block.payload...)
	}
	out = append(out, primary...)

	return out
}
