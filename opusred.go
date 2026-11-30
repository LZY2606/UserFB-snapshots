// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtp

import (
	"errors"
	"fmt"
	"time"
)

/*
RFC 2198, RTP Payload for Redundant Audio Data:

    0                   1                   2                   3
    0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
   +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
   |F|   block PT  |  timestamp offset         |   block length    |
   +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
   |F|   block PT  |  timestamp offset         |   block length    |
   +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
   |F|   block PT  |
   +-+-+-+-+-+-+-+-+

The F bit is set on every redundant block header and cleared on the primary
block header. All block headers are followed by the block data in the same
order, so the primary block data is last.
*/

const (
	// opusREDFollowBit marks a redundant block header.
	opusREDFollowBit = 0x80
	// opusREDBlockHeaderSize is the size of a redundant block header.
	opusREDBlockHeaderSize = 4
	// opusREDPrimaryHeaderSize is the size of the primary block header.
	opusREDPrimaryHeaderSize = 1
	// opusREDMaxBlockPayload is the largest payload describable by the 10-bit
	// block length field.
	opusREDMaxBlockPayload = 0x03FF
	// opusREDMaxTimestampOffset is the largest value of the 14-bit timestamp
	// offset field.
	opusREDMaxTimestampOffset = 0x3FFF
	// opusREDMaxRedundantBlocks is the number of earlier complete frames kept
	// in the two-frame history.
	opusREDMaxRedundantBlocks = 2
	// opusREDMaxPayloadType is the largest payload type representable in the
	// seven-bit block payload type fields.
	opusREDMaxPayloadType = 0x7F
	// opusREDMinMTU leaves room for the RTP header, the primary block header,
	// and at least one payload byte.
	opusREDMinMTU = 12 + opusREDPrimaryHeaderSize + 1
)

var (
	// ErrOpusREDEmptyPayload is returned when an empty Opus frame is passed to
	// Packetize. Silence must be signalled with SkipSamples.
	ErrOpusREDEmptyPayload = errors.New("opus red: empty payload")
	// ErrOpusREDInvalidDuration is returned when the requested duration is not
	// a positive number of clock ticks.
	ErrOpusREDInvalidDuration = errors.New("opus red: duration must be positive")
	// ErrOpusREDPayloadTypeOutOfRange is returned when a payload type does not
	// fit in the seven-bit payload type fields of an RFC 2198 payload.
	ErrOpusREDPayloadTypeOutOfRange = errors.New("opus red: payload type exceeds 7 bits")
	// ErrOpusREDPayloadTypeCollision is returned when the Opus and RED payload
	// types are the same.
	ErrOpusREDPayloadTypeCollision = errors.New("opus red: opus and red payload types must differ")
	// ErrOpusREDPacketTooLarge is returned when even a RED payload carrying
	// only the primary block would exceed the MTU.
	ErrOpusREDPacketTooLarge = errors.New("opus red: primary block does not fit MTU")
	// ErrOpusREDInvalidMTU is returned when the configured MTU cannot hold a
	// single-byte primary block.
	ErrOpusREDInvalidMTU = errors.New("opus red: MTU is too small")
	// ErrOpusREDNilSequencer is returned when no sequencer is configured.
	ErrOpusREDNilSequencer = errors.New("opus red: sequencer is nil")
)

// opusREDHistoryEntry is one earlier complete Opus frame. Payload is a private
// copy for frames that fit in a 10-bit block length; it is nil for oversized
// frames, which can never be carried as redundancy but still occupy a history
// slot so the two-frame window follows the original packets.
type opusREDHistoryEntry struct {
	payload   []byte
	timestamp uint64
}

// OpusREDPacketizer turns encoded Opus frames into RTP packets carrying RFC 2198
// RED payloads. The outer RTP header uses REDPayloadType while every block
// header uses the Opus payload type supplied with the frame.
//
// Up to two earlier complete frames are carried as redundant blocks when they
// fit in MTU. Timestamp arithmetic is wrap-aware and reported timestamps map
// back to the original frame timestamps with 32-bit arithmetic. A payload type
// change or Reset starts a new generation and never selects redundancy from the
// previous one.
type OpusREDPacketizer struct {
	MTU            uint16
	SSRC           uint32
	REDPayloadType uint8
	Sequencer      Sequencer
	Timestamp      uint32

	extendedTimestamp uint64
	history           []opusREDHistoryEntry
	generationValid   bool
	generationOpusPT  uint8
	generationREDPT   uint8
	absSendTime       int
	timegen           func() time.Time
}

// NewOpusREDPacketizer returns an Opus RED packetizer. redPayloadType is used
// for the outer RTP header and must differ from the Opus payload type supplied
// to Packetize; both must fit in seven bits. timestamp is the initial RTP
// timestamp.
func NewOpusREDPacketizer(
	mtu uint16,
	redPayloadType uint8,
	ssrc uint32,
	sequencer Sequencer,
	timestamp uint32,
) (*OpusREDPacketizer, error) {
	if mtu < opusREDMinMTU {
		return nil, fmt.Errorf("%w: got %d", ErrOpusREDInvalidMTU, mtu)
	}
	if redPayloadType > opusREDMaxPayloadType {
		return nil, fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeOutOfRange, redPayloadType)
	}
	if sequencer == nil {
		return nil, ErrOpusREDNilSequencer
	}

	return &OpusREDPacketizer{
		MTU:               mtu,
		SSRC:              ssrc,
		REDPayloadType:    redPayloadType,
		Sequencer:         sequencer,
		Timestamp:         timestamp,
		extendedTimestamp: uint64(timestamp),
		timegen:           time.Now,
	}, nil
}

// SetREDPayloadType changes the outer RED payload type. Changing the payload
// type starts a new generation: previously stored frames are not offered as
// redundancy afterwards.
func (p *OpusREDPacketizer) SetREDPayloadType(payloadType uint8) error {
	if payloadType > opusREDMaxPayloadType {
		return fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeOutOfRange, payloadType)
	}
	if p.generationValid && payloadType == p.generationOpusPT {
		return fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeCollision, payloadType)
	}
	if payloadType == p.REDPayloadType {
		return nil
	}

	p.REDPayloadType = payloadType
	p.clearHistory()
	p.generationValid = false

	return nil
}

// EnableAbsSendTime attaches an absolute send time header extension with the
// given extension ID to every packet. A value of 0 disables the extension. The
// extension's serialized size counts against the MTU.
func (p *OpusREDPacketizer) EnableAbsSendTime(value int) {
	p.absSendTime = value
}

// Reset discards the redundancy history and starts a new payload type
// generation. The RTP timestamp and sequence number continue from where they
// were.
func (p *OpusREDPacketizer) Reset() {
	p.clearHistory()
	p.generationValid = false
}

// SkipSamples advances the RTP clock without producing a packet or adding to
// the redundancy history. Earlier frames still expire once their true elapsed
// time leaves the 14-bit offset range.
func (p *OpusREDPacketizer) SkipSamples(skippedSamples uint32) {
	p.extendedTimestamp += uint64(skippedSamples)
	p.Timestamp = uint32(p.extendedTimestamp)
}

// Packetize encodes one complete Opus frame into a single RTP packet whose
// payload is an RFC 2198 RED payload. Candidates are considered from newest to
// oldest and written oldest to newest. A candidate that is too old, too large,
// or does not fit the MTU is skipped in favour of the next candidate.
//
// If the primary block alone fits, a RED payload containing only the primary
// block is returned. If the primary does not fit, an error is returned and the
// sequence number, RTP timestamp, generation, and history are left untouched.
// The Opus payload is copied, so the caller may reuse its buffer.
func (p *OpusREDPacketizer) Packetize(payload []byte, samples uint32, opusPayloadType uint8) (*Packet, error) {
	if len(payload) == 0 {
		return nil, ErrOpusREDEmptyPayload
	}
	if samples == 0 {
		return nil, ErrOpusREDInvalidDuration
	}
	if p.REDPayloadType > opusREDMaxPayloadType {
		return nil, fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeOutOfRange, p.REDPayloadType)
	}
	if opusPayloadType > opusREDMaxPayloadType {
		return nil, fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeOutOfRange, opusPayloadType)
	}
	if opusPayloadType == p.REDPayloadType {
		return nil, fmt.Errorf("%w: got %d", ErrOpusREDPayloadTypeCollision, opusPayloadType)
	}

	header := Header{
		Version:        2,
		Marker:         true,
		PayloadType:    p.REDPayloadType,
		Timestamp:      p.Timestamp,
		SSRC:           p.SSRC,
		SequenceNumber: 0,
	}
	if p.absSendTime != 0 {
		timegen := p.timegen
		if timegen == nil {
			timegen = time.Now
		}
		extensionPayload, err := NewAbsSendTimeExtension(timegen()).Marshal()
		if err != nil {
			return nil, err
		}
		// nolint:gosec // The extension ID is validated by SetExtension.
		if err := header.SetExtension(uint8(p.absSendTime), extensionPayload); err != nil {
			return nil, err
		}
	}

	headerSize := header.MarshalSize()
	available := int(p.MTU) - headerSize
	if available < opusREDPrimaryHeaderSize+len(payload) {
		return nil, fmt.Errorf("%w: %d bytes", ErrOpusREDPacketTooLarge, len(payload))
	}

	generationMatches := p.generationValid &&
		p.generationOpusPT == opusPayloadType &&
		p.generationREDPT == p.REDPayloadType

	type redundantBlock struct {
		payloadType uint8
		offset      uint32
		payload     []byte
	}

	selected := make([]redundantBlock, 0, opusREDMaxRedundantBlocks)
	totalSize := opusREDPrimaryHeaderSize + len(payload)
	if generationMatches {
		for i := len(p.history) - 1; i >= 0; i-- {
			entry := p.history[i]
			if len(entry.payload) == 0 || len(entry.payload) > opusREDMaxBlockPayload {
				continue
			}

			elapsed := p.extendedTimestamp - entry.timestamp
			if elapsed == 0 || elapsed > opusREDMaxTimestampOffset {
				continue
			}

			blockSize := opusREDBlockHeaderSize + len(entry.payload)
			if totalSize+blockSize > available {
				continue
			}

			selected = append(selected, redundantBlock{
				payloadType: opusPayloadType,
				offset:      uint32(elapsed), // nolint:gosec // Bounded by opusREDMaxTimestampOffset.
				payload:     entry.payload,
			})
			totalSize += blockSize
			if len(selected) == opusREDMaxRedundantBlocks {
				break
			}
		}
	}

	// Headers are serialized oldest first, followed by the primary header and
	// then all block data in the same order.
	redPayload := make([]byte, 0, totalSize)
	for i := len(selected) - 1; i >= 0; i-- {
		block := selected[i]
		field := block.offset<<10 | uint32(len(block.payload))
		redPayload = append(
			redPayload,
			opusREDFollowBit|block.payloadType,
			byte(field>>16),
			byte(field>>8),
			byte(field),
		)
	}
	redPayload = append(redPayload, opusPayloadType)
	for i := len(selected) - 1; i >= 0; i-- {
		redPayload = append(redPayload, selected[i].payload...)
	}
	redPayload = append(redPayload, payload...)

	packet := &Packet{Header: header, Payload: redPayload}
	// Audit the real serialized size, which includes the header extensions
	// enabled for this packet. Do it before any state changes so a packet that
	// does not fit leaves the sequence number, timestamp, and history untouched.
	serialized, err := packet.Marshal()
	if err != nil {
		return nil, err
	}
	if len(serialized) > int(p.MTU) {
		return nil, fmt.Errorf("%w: serialized size %d", ErrOpusREDPacketTooLarge, len(serialized))
	}

	packet.Header.SequenceNumber = p.Sequencer.NextSequenceNumber()

	if !generationMatches {
		p.clearHistory()
		p.generationValid = true
		p.generationOpusPT = opusPayloadType
		p.generationREDPT = p.REDPayloadType
	}
	p.remember(payload)
	p.extendedTimestamp += uint64(samples)
	p.Timestamp = uint32(p.extendedTimestamp)

	return packet, nil
}

func (p *OpusREDPacketizer) remember(payload []byte) {
	entry := opusREDHistoryEntry{timestamp: p.extendedTimestamp}
	if len(payload) <= opusREDMaxBlockPayload {
		entry.payload = append([]byte(nil), payload...)
	}

	if len(p.history) < opusREDMaxRedundantBlocks {
		p.history = append(p.history, entry)
		return
	}

	p.history[0] = p.history[1]
	p.history[1] = entry
}

func (p *OpusREDPacketizer) clearHistory() {
	for i := range p.history {
		p.history[i] = opusREDHistoryEntry{}
	}
	p.history = p.history[:0]
}
