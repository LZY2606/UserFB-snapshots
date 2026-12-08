// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// Package fragmentbuffer reassembles fragmented DTLS handshake messages.
package fragmentbuffer

import (
	"bytes"
	"math"
	"slices"

	dtlserrors "github.com/pion/dtls/v4/internal/errors"
	"github.com/pion/dtls/v4/pkg/protocol/handshake"
)

const (
	// 2 megabytes.
	fragmentBufferMaxSize  = 2000000
	fragmentBufferMaxCount = 1000
)

// segment is one contiguous run of bytes already received for a handshake
// message. offset is the position within the message body and data has length
// equal to the run length. The buffer owns data; it never aliases a caller
// read buffer. Segments of a message are sorted by offset, pairwise disjoint,
// and adjacent runs are coalesced, so together they describe exactly the
// unique bytes received so far.
type segment struct {
	offset uint32
	data   []byte
}

func (s segment) end() uint32 {
	return s.offset + uint32(len(s.data))
}

type parsedFragment struct {
	header handshake.Header
	data   []byte
}

// messageFragments is the reassembly state of one MessageSequenceNumber.
type messageFragments struct {
	// header carries the agreed Type, Length and MessageSequence of the
	// message; every fragment of the sequence must agree on Type and Length.
	header handshake.Header
	epoch  uint64

	// segments are the merged, disjoint, coalesced received byte runs.
	segments []segment

	// countedOffsets records the fragment start offsets whose resource usage
	// has already been charged against the buffer limits. A retransmitted
	// fragment at an already counted offset does not consume another fragment
	// slot, even when a lowered MTU re-fragments the message with a different
	// FragmentLength at the same start.
	countedOffsets map[uint32]struct{}
	// countedBytes is the sum of FragmentLength charged for countedOffsets.
	countedBytes uint32
}

// FragmentBuffer stores and reassembles fragmented DTLS handshake messages.
type FragmentBuffer struct {
	// cache maps MessageSequenceNumbers that hold fragments.
	cache map[uint16]*messageFragments

	currentMessageSequenceNumber uint16
	sequenceExhausted            bool

	totalBufferSize    int
	totalFragmentCount int
}

// New creates an empty FragmentBuffer.
func New() *FragmentBuffer {
	return &FragmentBuffer{cache: map[uint16]*messageFragments{}}
}

// current total size of buffer.
func (f *FragmentBuffer) size() int {
	return f.totalBufferSize
}

// AdvanceTo discards fragments for message sequences before messageSequence.
func (f *FragmentBuffer) AdvanceTo(messageSequence uint16) {
	if f.sequenceExhausted || messageSequence <= f.currentMessageSequenceNumber {
		return
	}

	for cachedSequence, cached := range f.cache {
		if cachedSequence >= messageSequence {
			continue
		}
		f.totalBufferSize -= int(cached.countedBytes)
		f.totalFragmentCount -= len(cached.countedOffsets)
		delete(f.cache, cachedSequence)
	}

	f.currentMessageSequenceNumber = messageSequence
}

// PushResult identifies retransmitted messages among the received fragments.
type PushResult struct {
	IsRetransmit bool
	// IsRetransmitStart reports an old message's offset-zero fragment.
	IsRetransmitStart bool
}

// sequencePlan accumulates the validated merge result for one message sequence
// while a Push is being planned. Nothing here touches f.cache until the whole
// batch has validated and passed the resource limits.
type sequencePlan struct {
	existing *messageFragments // nil when the sequence is not cached yet
	header   handshake.Header
	epoch    uint64

	segments []segment

	batchKeys map[uint32]struct{}
	newKeys   []uint32

	newFragmentCount int
	newBufferSize    int
}

// Push validates and adds handshake fragments from content to the buffer.
// content starts with a handshake header and may contain several concatenated
// handshake fragments (possibly of different messages).
//
// Fragments may be split arbitrarily, arrive out of order, repeat exactly, or
// overlap already received ranges with identical bytes (for example when a
// retransmission lowers the MTU and re-fragments the same message on different
// boundaries). Overlapping ranges whose bytes disagree, or metadata that does
// not match the cached message, reject the whole record with
// ErrInvalidPacket and leave the buffer untouched.
func (f *FragmentBuffer) Push(epoch uint64, content []byte) (PushResult, error) {
	parsed, err := parseFragments(content)
	if err != nil {
		return PushResult{}, err
	}

	slices.SortFunc(parsed, func(a, b parsedFragment) int {
		if a.header.MessageSequence != b.header.MessageSequence {
			return int(a.header.MessageSequence) - int(b.header.MessageSequence)
		}

		return int(a.header.FragmentOffset) - int(b.header.FragmentOffset)
	})

	// Wire bounds are checked for every fragment before any merge, matching
	// the historical validation order.
	for _, candidate := range parsed {
		if err := validateFragmentBounds(candidate.header); err != nil {
			return PushResult{}, err
		}
	}

	plans := make(map[uint16]*sequencePlan)
	var order []uint16
	var result PushResult

	for _, candidate := range parsed {
		header := candidate.header
		if f.sequenceExhausted || header.MessageSequence < f.currentMessageSequenceNumber {
			result.IsRetransmit = true
			result.IsRetransmitStart = result.IsRetransmitStart || header.FragmentOffset == 0

			continue
		}

		plan := plans[header.MessageSequence]
		if plan == nil {
			existing := f.cache[header.MessageSequence]
			plan = &sequencePlan{
				existing:  existing,
				header:    header,
				epoch:     epoch,
				batchKeys: map[uint32]struct{}{},
			}
			if existing != nil {
				if existing.epoch != epoch ||
					existing.header.Type != header.Type ||
					existing.header.Length != header.Length {
					return PushResult{}, dtlserrors.ErrInvalidPacket
				}
				// mergeFragment treats this as read-only input and returns a
				// new slice when it needs to change coverage.
				plan.segments = existing.segments
			}
			plans[header.MessageSequence] = plan
			order = append(order, header.MessageSequence)
		} else if plan.header.Type != header.Type || plan.header.Length != header.Length {
			// Fragments of the same message in one record must describe the
			// same handshake message.
			return PushResult{}, dtlserrors.ErrInvalidPacket
		}

		// Charge a fragment key once per cached offset and once per batch.
		offset := header.FragmentOffset
		alreadyCounted := false
		if plan.existing != nil {
			_, alreadyCounted = plan.existing.countedOffsets[offset]
		}
		if !alreadyCounted {
			if _, inBatch := plan.batchKeys[offset]; !inBatch {
				plan.batchKeys[offset] = struct{}{}
				plan.newKeys = append(plan.newKeys, offset)
				plan.newFragmentCount++
				plan.newBufferSize += int(header.FragmentLength)
			}
		}

		merged, err := mergeFragment(plan.segments, offset, candidate.data)
		if err != nil {
			return PushResult{}, err
		}
		plan.segments = merged
	}

	var newFragmentCount, newBufferSize int
	for _, seq := range order {
		plan := plans[seq]
		newFragmentCount += plan.newFragmentCount
		newBufferSize += plan.newBufferSize
	}

	if f.totalBufferSize+newBufferSize >= fragmentBufferMaxSize ||
		f.totalFragmentCount+newFragmentCount > fragmentBufferMaxCount {
		return PushResult{}, dtlserrors.ErrFragmentBufferOverflow
	}

	f.commit(plans, order)

	return result, nil
}

func (f *FragmentBuffer) commit(plans map[uint16]*sequencePlan, order []uint16) {
	for _, seq := range order {
		plan := plans[seq]
		if plan.existing != nil {
			message := plan.existing
			message.segments = plan.segments
			for _, offset := range plan.newKeys {
				message.countedOffsets[offset] = struct{}{}
			}
			message.countedBytes += uint32(plan.newBufferSize)
		} else {
			message := &messageFragments{
				header:         plan.header,
				epoch:          plan.epoch,
				segments:       plan.segments,
				countedOffsets: make(map[uint32]struct{}, len(plan.newKeys)),
				countedBytes:   uint32(plan.newBufferSize),
			}
			for _, offset := range plan.newKeys {
				message.countedOffsets[offset] = struct{}{}
			}
			f.cache[seq] = message
		}

		f.totalBufferSize += plan.newBufferSize
		f.totalFragmentCount += plan.newFragmentCount
	}
}

func parseFragments(content []byte) ([]parsedFragment, error) {
	parsed := make([]parsedFragment, 0)
	for remaining := content; len(remaining) != 0; {
		var header handshake.Header
		if err := header.Unmarshal(remaining); err != nil {
			return nil, err
		}

		end := handshake.HeaderLength + int(header.FragmentLength)
		if end > len(remaining) {
			return nil, dtlserrors.ErrBufferTooSmall
		}
		parsed = append(parsed, parsedFragment{
			header: header,
			data:   remaining[handshake.HeaderLength:end],
		})
		remaining = remaining[end:]
	}

	return parsed, nil
}

func validateFragmentBounds(header handshake.Header) error {
	if header.FragmentOffset > header.Length ||
		header.FragmentLength > header.Length-header.FragmentOffset {
		return dtlserrors.ErrInvalidPacket
	}

	return nil
}

// mergeFragment adds the fragment covering [offset, offset+len(data)) to segs.
// segs must be sorted by offset, disjoint and coalesced. Every overlapping
// byte must equal the already stored content; otherwise ErrInvalidPacket is
// returned and segs is left usable. On success it returns the new sorted,
// coalesced segment list. The input segment slice and its byte arrays are
// never modified; bytes from the fragment are copied into the result.
func mergeFragment(segs []segment, offset uint32, data []byte) ([]segment, error) {
	fragmentEnd := offset + uint32(len(data))

	// Find the run of segments that overlap or are directly adjacent to the
	// new range. Segment ends are strictly increasing because the list is
	// sorted and coalesced.
	first := 0
	for first < len(segs) && segs[first].end() < offset {
		first++
	}
	last := first
	for last < len(segs) && segs[last].offset <= fragmentEnd {
		last++
	}

	// Fast path: the fragment is already fully covered by one existing
	// segment with identical bytes. No new storage is needed.
	if first+1 == last {
		s := segs[first]
		sEnd := s.end()
		if s.offset <= offset && fragmentEnd <= sEnd {
			if bytes.Equal(data, s.data[offset-s.offset:fragmentEnd-s.offset]) {
				return segs, nil
			}

			return nil, dtlserrors.ErrInvalidPacket
		}
	}

	mergedOffset := offset
	mergedEnd := fragmentEnd
	for i := first; i < last; i++ {
		s := &segs[i]
		sEnd := s.end()
		if s.offset < mergedOffset {
			mergedOffset = s.offset
		}
		if sEnd > mergedEnd {
			mergedEnd = sEnd
		}
		if sEnd > offset && s.offset < fragmentEnd {
			// Real overlap: the shared bytes must agree.
			overlapStart := max(offset, s.offset)
			overlapEnd := min(fragmentEnd, sEnd)
			if !bytes.Equal(data[overlapStart-offset:overlapEnd-offset],
				s.data[overlapStart-s.offset:overlapEnd-s.offset]) {
				return nil, dtlserrors.ErrInvalidPacket
			}
		}
	}

	merged := make([]byte, mergedEnd-mergedOffset)
	copy(merged[offset-mergedOffset:], data)
	for i := first; i < last; i++ {
		s := &segs[i]
		copy(merged[s.offset-mergedOffset:], s.data)
	}

	out := make([]segment, 0, len(segs)-(last-first)+1)
	out = append(out, segs[:first]...)
	out = append(out, segment{offset: mergedOffset, data: merged})
	out = append(out, segs[last:]...)

	return out, nil
}

// complete reports whether every byte of the declared message body has been
// received. Coalesced segments make this a single contiguous run at offset 0
// for non-empty messages; an empty (Length == 0) message is complete as soon
// as its zero-length fragment established the sequence.
func (m *messageFragments) complete() bool {
	if m.header.Length == 0 {
		return true
	}

	return len(m.segments) == 1 &&
		m.segments[0].offset == 0 &&
		uint32(len(m.segments[0].data)) == m.header.Length
}

// Pop returns the next complete handshake message and its record epoch.
func (f *FragmentBuffer) Pop() (content []byte, epoch uint64) {
	if f.sequenceExhausted {
		return nil, 0
	}

	message, ok := f.cache[f.currentMessageSequenceNumber]
	if !ok || !message.complete() {
		return nil, 0
	}

	var body []byte
	if message.header.Length > 0 {
		body = message.segments[0].data
	}

	header := message.header
	header.FragmentOffset = 0
	header.FragmentLength = header.Length

	rawHeader, _ := header.Marshal()
	rawMessage := make([]byte, 0, len(rawHeader)+len(body))
	rawMessage = append(rawMessage, rawHeader...)
	rawMessage = append(rawMessage, body...)

	messageEpoch := message.epoch

	f.totalBufferSize -= int(message.countedBytes)
	f.totalFragmentCount -= len(message.countedOffsets)

	delete(f.cache, f.currentMessageSequenceNumber)
	// Deliver the final sequence once, then treat all further input as old.
	// Wrapping would let new content reuse an authenticated message sequence.
	if f.currentMessageSequenceNumber == math.MaxUint16 {
		f.sequenceExhausted = true
	} else {
		f.currentMessageSequenceNumber++
	}

	return rawMessage, messageEpoch
}
