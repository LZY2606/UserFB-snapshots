// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package codecs

import (
	"errors"
	"fmt"
	"sort"
	"time"

	"github.com/pion/rtp"
)

const (
	h264ClockRate = 90000

	minPlayoutWindow = 2
	maxPlayoutWindow = 512
)

var (
	errH264PlayoutPayloadType  = errors.New("h264: payload type must not exceed 127")
	errH264PlayoutNegativeTime = errors.New("h264: base time and delay must not be negative")
	errH264PlayoutWindow       = errors.New("h264: window must be between 2 and 512")
	errH264PlayoutRTPVersion   = errors.New("h264: not an RTP version 2 packet")
	errH264PlayoutSSRC         = errors.New("h264: packet SSRC does not match playout")
	errH264PlayoutPacketType   = errors.New("h264: packet payload type does not match playout")
	errH264PlayoutNegativeDue  = errors.New("h264: packet timestamp precedes the base timestamp")
	errH264PlayoutDeadline     = errors.New("h264: packet arrived after its deadline")
	errH264PlayoutProcessed    = errors.New("h264: access unit has already been processed")
	errH264PlayoutWindowFull   = errors.New("h264: playout buffer is full")
	errH264PlayoutDuplicate    = errors.New("h264: sequence number already buffered for another access unit")
)

// H264Frame is one playable access unit produced by H264Playout.
type H264Frame struct {
	// Timestamp is the RTP timestamp of the access unit.
	Timestamp uint32
	// Due is the media time at which the access unit became due.
	Due time.Duration
	// AnnexB is the access unit as an Annex-B byte stream (or length prefixed
	// when the internal depacketizer has IsAVC set).
	AnnexB []byte
}

// h264AccessUnit collects the packets of a single timestamp while they wait
// for their deadline.
type h264AccessUnit struct {
	timestamp uint32
	media     int64
	due       time.Duration
	bytes     int
	order     []*rtp.Packet
	packets   map[uint16]*rtp.Packet
}

// H264Playout reassembles H.264 access units from RTP datagrams and releases
// them in media time order once their deadline has passed.
//
// It handles a single SSRC and a single payload type. All methods must be
// called from one goroutine; time is supplied by the caller through now and is
// assumed to be non-negative and monotonic.
type H264Playout struct {
	ssrc          uint32
	pt            uint8
	baseTimestamp uint32
	baseTime      time.Duration
	delay         time.Duration
	window        int

	dep *H264Packet

	pending     map[uint32]*h264AccessUnit
	buffered    map[uint16]uint32
	packetCount int

	frontier     time.Duration
	haveFrontier bool

	lastSeq     uint16
	haveLastSeq bool

	waitingIDR bool
}

// NewH264Playout returns a playout queue for a single H.264 RTP stream.
//
// An access unit with RTP timestamp timestamp is due at
// baseTime + delay + int64(int32(timestamp-baseTimestamp))*time.Second/90000.
// window bounds the total number of buffered RTP packets.
func NewH264Playout(
	ssrc uint32,
	pt uint8,
	baseTimestamp uint32,
	baseTime time.Duration,
	delay time.Duration,
	window int,
) (*H264Playout, error) {
	if pt > 127 {
		return nil, errH264PlayoutPayloadType
	}
	if baseTime < 0 || delay < 0 {
		return nil, errH264PlayoutNegativeTime
	}
	if window < minPlayoutWindow || window > maxPlayoutWindow {
		return nil, errH264PlayoutWindow
	}

	return &H264Playout{
		ssrc:          ssrc,
		pt:            pt,
		baseTimestamp: baseTimestamp,
		baseTime:      baseTime,
		delay:         delay,
		window:        window,
		dep:           &H264Packet{},
		pending:       make(map[uint32]*h264AccessUnit),
		buffered:      make(map[uint16]uint32),
		waitingIDR:    true,
	}, nil
}

// Reset clears the buffered access units, the expiry frontier and the
// reference state. The construction parameters are preserved.
func (p *H264Playout) Reset() {
	p.pending = make(map[uint32]*h264AccessUnit)
	p.buffered = make(map[uint16]uint32)
	p.packetCount = 0
	p.frontier = 0
	p.haveFrontier = false
	p.lastSeq = 0
	p.haveLastSeq = false
	p.waitingIDR = true
	p.dep = &H264Packet{}
}

// Push validates one RTP datagram and buffers it for its access unit.
//
// The raw datagram is copied before being stored, so the caller may reuse raw
// after Push returns. Malformed datagrams, foreign SSRC or payload type, and
// packets that arrive after their deadline are rejected without changing any
// buffered data or reference state. A repeated packet is accepted as a no-op
// and returns nil.
func (p *H264Playout) Push(raw []byte, now time.Duration) error { //nolint:cyclop
	var packet rtp.Packet
	if err := packet.Unmarshal(raw); err != nil {
		return fmt.Errorf("h264: invalid RTP packet: %w", err)
	}

	if packet.Version != 2 {
		return errH264PlayoutRTPVersion
	}
	if packet.SSRC != p.ssrc {
		return errH264PlayoutSSRC
	}
	if packet.PayloadType != p.pt {
		return errH264PlayoutPacketType
	}

	size, err := analyzeH264Payload(packet.Payload)
	if err != nil {
		return err
	}

	due, media, err := p.timingFor(packet.Timestamp)
	if err != nil {
		return err
	}

	if p.haveFrontier && due <= p.frontier {
		return errH264PlayoutProcessed
	}
	if now > due {
		return errH264PlayoutDeadline
	}

	// A packet that is already buffered for this timestamp is a legal
	// duplicate: it changes nothing and is accepted as a no-op. The same
	// sequence number belonging to a different timestamp is a conflict, which
	// must leave the buffered packet untouched.
	if timestamp, ok := p.buffered[packet.SequenceNumber]; ok {
		if timestamp == packet.Timestamp {
			return nil
		}

		return errH264PlayoutDuplicate
	}

	au := p.pending[packet.Timestamp]

	if p.packetCount >= p.window {
		return errH264PlayoutWindowFull
	}

	auBytes := size
	if au != nil {
		auBytes += au.bytes
	}
	if auBytes > maxAccessUnitBytes {
		return errH264AccessUnitTooLarge
	}

	stored := &rtp.Packet{
		Header: rtp.Header{
			Version:        packet.Version,
			Marker:         packet.Marker,
			PayloadType:    packet.PayloadType,
			SequenceNumber: packet.SequenceNumber,
			Timestamp:      packet.Timestamp,
			SSRC:           packet.SSRC,
		},
	}
	stored.Payload = make([]byte, len(packet.Payload))
	copy(stored.Payload, packet.Payload)

	if au == nil {
		au = &h264AccessUnit{
			timestamp: packet.Timestamp,
			media:     media,
			due:       due,
			packets:   make(map[uint16]*rtp.Packet),
		}
		p.pending[packet.Timestamp] = au
	}

	au.order = append(au.order, stored)
	au.packets[stored.SequenceNumber] = stored
	au.bytes += size
	p.buffered[stored.SequenceNumber] = stored.Timestamp
	p.packetCount++

	return nil
}

// Advance consumes every buffered access unit whose deadline is at or before
// now, in ascending media time, and returns the playable frames.
//
// Only complete access units that contain a VCL NAL unit are emitted, and only
// when the reference state allows delivery. Incomplete access units are
// discarded when they expire.
func (p *H264Playout) Advance(now time.Duration) []H264Frame {
	var due []*h264AccessUnit

	for _, au := range p.pending {
		if au.due <= now {
			due = append(due, au)
		}
	}

	if len(due) == 0 {
		return nil
	}

	sort.Slice(due, func(i, j int) bool {
		if due[i].media == due[j].media {
			return due[i].due < due[j].due
		}

		return due[i].media < due[j].media
	})

	frames := make([]H264Frame, 0, len(due))

	for _, au := range due {
		delete(p.pending, au.timestamp)
		for _, packet := range au.order {
			delete(p.buffered, packet.SequenceNumber)
		}
		p.packetCount -= len(au.order)

		if frame := p.consume(au); frame != nil {
			frames = append(frames, *frame)
		}

		p.frontier = au.due
		p.haveFrontier = true
	}

	return frames
}

// timingFor maps an RTP timestamp to its media time and playout deadline.
func (p *H264Playout) timingFor(timestamp uint32) (time.Duration, int64, error) {
	media := int64(int32(timestamp - p.baseTimestamp)) //nolint:gosec // intentional wrap-around
	if media < 0 {
		return 0, 0, errH264PlayoutNegativeDue
	}

	return p.baseTime + p.delay + time.Duration(media)*time.Second/h264ClockRate, media, nil
}

// orderAccessUnit returns the buffered packets in sequence order, starting at
// the AUD when present. It is safe to call on an incomplete access unit.
func orderAccessUnit(au *h264AccessUnit) []*rtp.Packet {
	list := make([]*rtp.Packet, len(au.order))
	copy(list, au.order)

	if len(list) <= 1 {
		return list
	}

	start := list[0].SequenceNumber

	if aud, ok := findAUD(list); ok {
		start = aud
	} else {
		for _, packet := range list {
			if _, ok := au.packets[packet.SequenceNumber-1]; !ok {
				start = packet.SequenceNumber

				break
			}
		}
	}

	sort.SliceStable(list, func(i, j int) bool {
		return int16(list[i].SequenceNumber-start) < int16(list[j].SequenceNumber-start) //nolint:gosec // bounded span
	})

	return list
}

func findAUD(packets []*rtp.Packet) (uint16, bool) {
	for _, packet := range packets {
		if isSingleAUDNALU(packet.Payload) {
			return packet.SequenceNumber, true
		}
	}

	return 0, false
}

// consume evaluates one expired access unit, updates the reference state and
// returns a frame when it may be played.
func (p *H264Playout) consume(au *h264AccessUnit) *H264Frame { //nolint:cyclop
	ordered := orderAccessUnit(au)

	firstSeq := ordered[0].SequenceNumber
	lastSeq := ordered[len(ordered)-1].SequenceNumber

	if p.haveLastSeq && firstSeq != p.lastSeq+1 {
		p.waitingIDR = true
	}
	p.lastSeq = lastSeq
	p.haveLastSeq = true

	annexB, err := p.dep.UnmarshalAccessUnit(ordered)
	if err != nil {
		p.waitingIDR = true

		return nil
	}

	hasVCL := false
	hasIDR := false

	for _, packet := range ordered {
		vcl, idr := accessUnitNALUClass(packet.Payload)
		hasVCL = hasVCL || vcl
		hasIDR = hasIDR || idr
	}

	if !hasVCL {
		return nil
	}

	if p.waitingIDR {
		if !hasIDR {
			return nil
		}
		p.waitingIDR = false
	}

	return &H264Frame{
		Timestamp: au.timestamp,
		Due:       au.due,
		AnnexB:    annexB,
	}
}

// accessUnitNALUClass reports whether a payload carries a VCL NAL unit and
// whether it carries an IDR slice.
func accessUnitNALUClass(payload []byte) (bool, bool) {
	classify := func(naluType byte) (bool, bool) {
		return naluType >= 1 && naluType <= 5, naluType == 5
	}

	switch naluType := payload[0] & naluTypeBitmask; naluType {
	case fuaNALUType:
		if len(payload) < fuaHeaderSize {
			return false, false
		}

		return classify(payload[1] & naluTypeBitmask)
	case stapaNALUType:
		var vcl, idr bool
		offset := stapaHeaderSize
		for offset+stapaNALULengthSize <= len(payload) {
			size := int(payload[offset])<<8 | int(payload[offset+1])
			offset += stapaNALULengthSize
			if size == 0 || size > len(payload)-offset {
				break
			}

			itemVCL, itemIDR := classify(payload[offset] & naluTypeBitmask)
			vcl = vcl || itemVCL
			idr = idr || itemIDR
			offset += size
		}

		return vcl, idr
	default:
		return classify(naluType)
	}
}
