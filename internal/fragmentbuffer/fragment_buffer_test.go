// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package fragmentbuffer

import (
	"bytes"
	"testing"

	dtlserrors "github.com/pion/dtls/v4/internal/errors"
	"github.com/pion/dtls/v4/pkg/protocol/handshake"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func TestFragmentBuffer(t *testing.T) {
	single := []byte{0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xfe, 0xff, 0x00}
	fragment := func(offset byte) []byte {
		return []byte{0x0b, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, offset, 0x00, 0x00, 0x05, offset, offset + 1, offset + 2, offset + 3, offset + 4}
	}
	fragments := [][]byte{fragment(0), fragment(5), fragment(10)}
	reassembled := [][]byte{{0x0b, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e}}
	for _, test := range []struct {
		Name     string
		In       [][]byte
		Expected [][]byte
		Epoch    uint64
	}{
		{
			Name: "Single Fragment", In: [][]byte{single}, Expected: [][]byte{single}, Epoch: 0,
		},
		{
			Name: "Single Fragment Epoch 3", In: [][]byte{single}, Expected: [][]byte{single}, Epoch: 3,
		},
		{
			Name: "Full Width Epoch", In: fragments, Expected: reassembled, Epoch: ^uint64(0),
		},
		{
			Name: "Multiple Fragments", In: fragments, Expected: reassembled, Epoch: 0,
		},
		{
			Name: "Multiple Unordered Fragments", In: [][]byte{fragments[0], fragments[2], fragments[1]}, Expected: reassembled, Epoch: 0,
		},
		{
			Name: "Multiple Handshakes in Single Fragment",
			In: [][]byte{
				{
					0x03, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01, /*handshake msg 1*/
					0x03, 0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01, /*handshake msg 2*/
					0x03, 0x00, 0x00, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01, /*handshake msg 3*/
				},
			},
			Expected: [][]byte{
				{0x03, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01},
				{0x03, 0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01},
				{0x03, 0x00, 0x00, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x01, 0x01},
			},
			Epoch: 0,
		},
		// Assert that a zero length fragment doesn't cause the fragmentBuffer to enter an infinite loop
		{Name: "Zero Length Fragment", In: [][]byte{{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}}, Expected: [][]byte{{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}}, Epoch: 0},
		// Gaps must not be reassembled.
		{Name: "Not Aligned Fragments", In: [][]byte{{0x0b, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0x02, 0x03, 0x04}, {0x0b, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x05, 0x05, 0x06, 0x07, 0x08, 0x09}}, Expected: [][]byte{nil}, Epoch: 0},
	} {
		t.Run(test.Name, func(t *testing.T) {
			fragmentBuffer := New()
			for _, frag := range test.In {
				_, err := fragmentBuffer.Push(test.Epoch, frag)
				assert.NoError(t, err)
			}

			for _, expected := range test.Expected {
				out, epoch := fragmentBuffer.Pop()
				assert.Equalf(t, expected, out, "fragmentBuffer '%s' pop should return expected output", test.Name)
				assert.Equalf(t, test.Epoch, epoch, "fragmentBuffer returend wrong epoch")
			}

			frag, _ := fragmentBuffer.Pop()
			assert.Nilf(t, frag, "fragmentBuffer '%s' pop should return nil when no more fragments are available", test.Name)
		})
	}
}

func TestFragmentBuffer_Overflow(t *testing.T) {
	fragmentBuffer := New()

	small := marshalHandshakeContent(t, handshake.Header{Type: handshake.TypeHelloVerifyRequest, Length: 3, FragmentLength: 3})
	_, err := fragmentBuffer.Push(0, small)
	require.NoError(t, err)

	large := marshalHandshakeContent(t, handshake.Header{Type: handshake.TypeCertificate, Length: fragmentBufferMaxSize, MessageSequence: 1, FragmentLength: fragmentBufferMaxSize})
	_, err = fragmentBuffer.Push(0, large)
	assert.ErrorIs(t, err, dtlserrors.ErrFragmentBufferOverflow,
		"Pushing a large buffer should return an overflow error")

	content, epoch := fragmentBuffer.Pop()
	assert.Equal(t, small, content)
	assert.Equal(t, uint64(0), epoch)
	content, _ = fragmentBuffer.Pop()
	assert.Nil(t, content)
}

func TestFragmentBufferDuplicateBatch(t *testing.T) {
	buffer := New()
	var batch []byte
	for offset := range uint32(990) {
		batch = append(batch, marshalHandshakeContent(t, handshake.Header{
			Type: handshake.TypeCertificate, Length: 1000, FragmentOffset: offset, FragmentLength: 1,
		})...)
	}
	_, err := buffer.Push(0, batch)
	require.NoError(t, err)
	_, err = buffer.Push(0, batch)
	require.NoError(t, err)
	assert.Equal(t, 990, buffer.totalFragmentCount)
	assert.Equal(t, 990, buffer.totalBufferSize)
	batch[len(batch)-1] ^= 1
	_, err = buffer.Push(0, batch)
	assert.ErrorIs(t, err, dtlserrors.ErrInvalidPacket)
}

// TestFragmentBuffer_RefragmentationOverlaps mirrors the field failure: every
// retransmission lowers the MTU and re-cuts the same message on different
// boundaries, so new fragments partially overlap already received ranges with
// identical bytes. All schemes must merge into the original message.
func TestFragmentBuffer_RefragmentationOverlaps(t *testing.T) {
	body := make([]byte, 300)
	for i := range body {
		body[i] = byte(i*7 + 1)
	}
	wantHeader := handshake.Header{
		Type:            handshake.TypeCertificate,
		Length:          uint32(len(body)),
		MessageSequence: 2,
	}
	want := marshalHandshakeMessage(t, wantHeader, body)

	schemeA := fragmentSet(t, wantHeader, body, []uint32{0, 100, 200}, []uint32{100, 100, 100})
	schemeB := fragmentSet(t, wantHeader, body, []uint32{0, 70, 140, 210, 280}, []uint32{70, 70, 70, 70, 20})
	// A third scheme with yet another grid, plus exact duplicates.
	schemeC := fragmentSet(t, wantHeader, body, []uint32{0, 137, 274}, []uint32{137, 137, 26})

	buffer := New()
	buffer.AdvanceTo(2) // sequence 2 is the current message (seq 1 already delivered)

	// Feed scheme A in order, then a shuffled mix of B and C and duplicates.
	require.NoError(t, pushAll(t, buffer, 0, schemeA...))
	for _, rec := range shuffled(schemeB, schemeC, schemeA[:1]) {
		_, err := buffer.Push(0, rec)
		require.NoError(t, err)
	}
	// Re-feed the whole B scheme as a retransmission of the still-current seq.
	require.NoError(t, pushAll(t, buffer, 0, schemeB...))

	// All schemes overlap on the same body bytes; the merged store must hold
	// each byte exactly once rather than one copy per fragmentation scheme.
	message := buffer.cache[2]
	require.NotNil(t, message)
	var uniqueBytes int
	for _, s := range message.segments {
		uniqueBytes += len(s.data)
	}
	assert.Equal(t, len(body), uniqueBytes)
	require.Len(t, message.segments, 1)
	assert.Equal(t, uint32(0), message.segments[0].offset)

	out, epoch := buffer.Pop()
	require.NotNil(t, out)
	assert.Equal(t, want, out)
	assert.Equal(t, uint64(0), epoch)
	assert.Nil(t, mustPop(t, buffer))
	assert.Nil(t, buffer.cache[2])
}

// TestFragmentBuffer_ConsistentPartialOverlapMerge exercises arbitrary
// boundaries that overlap both cached runs and other fragments in the same
// record, with all bytes agreeing.
func TestFragmentBuffer_ConsistentPartialOverlapMerge(t *testing.T) {
	buffer := New()
	header := func(offset, length uint32) handshake.Header {
		return handshake.Header{Type: handshake.TypeCertificate, Length: 10, FragmentOffset: offset, FragmentLength: length}
	}
	zeros := func(n int) []byte { return make([]byte, n) }

	_, err := buffer.Push(0, marshalFragments(t,
		fragmentSpec{header: header(6, 2), data: zeros(2)},
		fragmentSpec{header: header(2, 2), data: zeros(2)},
	))
	require.NoError(t, err)

	// Overlaps the cached [2,4) run at byte 2 with identical zero bytes.
	_, err = buffer.Push(0, marshalFragments(t, fragmentSpec{header: header(0, 3), data: zeros(3)}))
	require.NoError(t, err)
	// The old strict-neighbor cases are now consistent extensions.
	for _, candidate := range []handshake.Header{header(0, 3), header(3, 2), header(4, 3)} {
		_, err = buffer.Push(0, marshalFragments(t, fragmentSpec{header: candidate, data: zeros(int(candidate.FragmentLength))}))
		require.NoError(t, err)
	}
	_, err = buffer.Push(0, marshalFragments(t,
		fragmentSpec{header: header(8, 2), data: zeros(2)},
		fragmentSpec{header: header(0, 2), data: zeros(2)},
		fragmentSpec{header: header(4, 2), data: zeros(2)},
	))
	require.NoError(t, err)

	content, _ := buffer.Pop()
	assert.Equal(t, marshalHandshakeContent(t, header(0, 10)), content)
}

// TestFragmentBuffer_ConflictOverlapRejectsAndKeepsCache verifies that a
// byte mismatch in an overlapping range (against cached content) rejects the
// whole record with ErrInvalidPacket and changes neither content nor counters.
func TestFragmentBuffer_ConflictOverlapRejectsAndKeepsCache(t *testing.T) {
	buffer := New()
	h := handshake.Header{Type: handshake.TypeCertificate, Length: 4, FragmentLength: 2}
	base := marshalFragments(t, fragmentSpec{header: h, data: []byte{0x10, 0x20}})
	_, err := buffer.Push(7, base)
	require.NoError(t, err)
	assert.Equal(t, 2, buffer.totalBufferSize)
	assert.Equal(t, 1, buffer.totalFragmentCount)

	// Candidate [1,3) overlaps cached [0,2) at body byte 1: 0xFF != 0x20.
	bad := marshalFragments(t, fragmentSpec{
		header: handshake.Header{Type: handshake.TypeCertificate, Length: 4, FragmentOffset: 1, FragmentLength: 2},
		data:   []byte{0xFF, 0x30},
	})
	_, err = buffer.Push(7, bad)
	assert.ErrorIs(t, err, dtlserrors.ErrInvalidPacket)

	message := buffer.cache[0]
	require.NotNil(t, message)
	require.Len(t, message.segments, 1)
	assert.Equal(t, uint32(0), message.segments[0].offset)
	assert.Equal(t, []byte{0x10, 0x20}, message.segments[0].data)
	assert.Equal(t, 2, buffer.totalBufferSize)
	assert.Equal(t, 1, buffer.totalFragmentCount)

	// The valid remainder still reassembles the original message.
	done := marshalFragments(t, fragmentSpec{
		header: handshake.Header{Type: handshake.TypeCertificate, Length: 4, FragmentOffset: 2, FragmentLength: 2},
		data:   []byte{0x30, 0x40},
	})
	_, err = buffer.Push(7, done)
	require.NoError(t, err)
	out, epoch := buffer.Pop()
	require.NotNil(t, out)
	assert.Equal(t, uint64(7), epoch)
	wantHeader := h
	wantHeader.FragmentOffset = 0
	wantHeader.FragmentLength = 4
	assert.Equal(t, marshalHandshakeMessage(t, wantHeader, []byte{0x10, 0x20, 0x30, 0x40}), out)
}

// TestFragmentBuffer_ConflictWithinBatchRejectsWholeRecord ensures two
// conflicting fragments in the same record reject the entire Push even when
// the batch also contains a perfectly valid fragment of another sequence.
func TestFragmentBuffer_ConflictWithinBatchRejectsWholeRecord(t *testing.T) {
	buffer := New()
	buffer.AdvanceTo(1)
	good := handshake.Header{Type: handshake.TypeCertificate, MessageSequence: 1, Length: 2, FragmentLength: 2}
	conflictA := handshake.Header{Type: handshake.TypeCertificate, MessageSequence: 2, Length: 4, FragmentOffset: 0, FragmentLength: 3}
	conflictB := handshake.Header{Type: handshake.TypeCertificate, MessageSequence: 2, Length: 4, FragmentOffset: 2, FragmentLength: 2}

	batch := marshalFragments(t,
		fragmentSpec{header: good, data: []byte{0xaa, 0xbb}},
		fragmentSpec{header: conflictA, data: []byte{0x00, 0x00, 0x00}},
		// Overlaps conflictA on [2,3) but disagrees (0x01 vs 0x00).
		fragmentSpec{header: conflictB, data: []byte{0x01, 0x00}},
	)
	_, err := buffer.Push(0, batch)
	assert.ErrorIs(t, err, dtlserrors.ErrInvalidPacket)
	assert.Empty(t, buffer.cache)
	assert.Zero(t, buffer.totalBufferSize)
	assert.Zero(t, buffer.totalFragmentCount)

	// The buffer is still usable afterwards.
	_, err = buffer.Push(0, marshalHandshakeContent(t, good))
	require.NoError(t, err)
	out, _ := buffer.Pop()
	require.NotNil(t, out)
	assert.Equal(t, marshalHandshakeContent(t, good), out)
}

// TestFragmentBuffer_DeliveryTiming verifies the message is only returned once
// the final gap is filled, and that the completing record is the one that
// triggers delivery in the same Push.
func TestFragmentBuffer_DeliveryTiming(t *testing.T) {
	buffer := New()
	h := handshake.Header{Type: handshake.TypeCertificate, Length: 6}

	// Receive [0,2) and [4,6); gap [2,4).
	_, err := buffer.Push(0, marshalFragments(t,
		fragmentSpec{header: withOffset(h, 0, 2), data: []byte{0, 1}},
		fragmentSpec{header: withOffset(h, 4, 2), data: []byte{4, 5}},
	))
	require.NoError(t, err)
	assert.Nil(t, mustPop(t, buffer))

	// A consistent overlapping fragment [1,5) fills the gap; the Push that
	// carries it must make the message available immediately.
	_, err = buffer.Push(0, marshalFragments(t, fragmentSpec{
		header: withOffset(h, 1, 4),
		data:   []byte{1, 2, 3, 4},
	}))
	require.NoError(t, err)

	out, epoch := buffer.Pop()
	require.NotNil(t, out, "message must be delivered by the Push that fills the last gap")
	assert.Equal(t, uint64(0), epoch)
	want := marshalHandshakeMessage(t, withOffset(h, 0, 6), []byte{0, 1, 2, 3, 4, 5})
	assert.Equal(t, want, out)
	assert.Nil(t, mustPop(t, buffer))
}

// TestFragmentBuffer_DeliveredSequenceIsRetransmit reports fragments of
// already delivered sequences as retransmits without re-buffering them.
func TestFragmentBuffer_DeliveredSequenceIsRetransmit(t *testing.T) {
	buffer := New()
	first := handshake.Header{Type: handshake.TypeServerHello, Length: 1, FragmentLength: 1}

	_, err := buffer.Push(0, marshalHandshakeContent(t, first))
	require.NoError(t, err)
	out, _ := buffer.Pop()
	require.NotNil(t, out)
	assert.Equal(t, uint16(1), buffer.currentMessageSequenceNumber) // seq 0 delivered, cursor advanced
	assert.True(t, buffer.cache == nil || len(buffer.cache) == 0)

	// The same offset-zero fragment now belongs to an old sequence.
	result, err := buffer.Push(0, marshalHandshakeContent(t, first))
	require.NoError(t, err)
	assert.Equal(t, PushResult{IsRetransmit: true, IsRetransmitStart: true}, result)
	assert.Empty(t, buffer.cache)
	assert.Zero(t, buffer.totalFragmentCount)
}

// TestFragmentBuffer_SparseLongMessageGrowsWithReceivedBytes ensures a huge
// declared message with only scattered small fragments does not allocate the
// declared length and retains bytes proportional to what arrived.
func TestFragmentBuffer_SparseLongMessageGrowsWithReceivedBytes(t *testing.T) {
	buffer := New()
	const declared = uint32(1_000_000)
	h := handshake.Header{Type: handshake.TypeCertificate, MessageSequence: 3, Length: declared}
	frags := []fragmentSpec{
		{header: withOffset(h, 0, 10), data: bytes.Repeat([]byte{0x11}, 10)},
		{header: withOffset(h, 500_000, 10), data: bytes.Repeat([]byte{0x22}, 10)},
		{header: withOffset(h, 999_999, 1), data: []byte{0x33}},
	}
	_, err := buffer.Push(0, marshalFragments(t, frags...))
	require.NoError(t, err)

	message := buffer.cache[3]
	require.NotNil(t, message)
	var retainedBytes int
	for _, s := range message.segments {
		retainedBytes += len(s.data)
	}
	assert.Equal(t, 21, retainedBytes, "only received bytes may be retained")
	assert.Len(t, message.segments, 3)
	assert.Less(t, len(message.segments), int(declared))
	assert.False(t, message.complete())
	assert.Nil(t, mustPop(t, buffer))

	// The limits still count the three fragment pieces.
	assert.Equal(t, 3, buffer.totalFragmentCount)
	assert.Equal(t, 21, buffer.totalBufferSize)
}

func TestFragmentBuffer_TooSmall(t *testing.T) {
	fragmentBuffer := New()

	_, err := fragmentBuffer.Push(0, []byte{0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x00})
	assert.ErrorIs(t, err, dtlserrors.ErrBufferTooSmall, "Pushing a buffer that is smaller than fragment length should return an error")
}

func TestFragmentBuffer_UnmarshalInvalidHandshake(t *testing.T) {
	fragmentBuffer := New()

	_, err := fragmentBuffer.Push(0, []byte{0x03})
	assert.Error(t, err, "Pushing a buffer with partial handshake header should return an error")
}

func TestFragmentBuffer_InvalidBatchDoesNotCommit(t *testing.T) {
	fragmentBuffer := New()
	valid := marshalHandshakeContent(t, handshake.Header{
		Type:           handshake.TypeCertificate,
		Length:         1,
		FragmentLength: 1,
	})
	batch := append(append([]byte{}, valid...), 0x03)

	_, err := fragmentBuffer.Push(0, batch)
	require.Error(t, err)
	assert.Empty(t, fragmentBuffer.cache)
	assert.Zero(t, fragmentBuffer.totalBufferSize)
	assert.Zero(t, fragmentBuffer.totalFragmentCount)
}

func TestFragmentBuffer_InvalidFragmentDoesNotMutateCache(t *testing.T) {
	baseHeader := handshake.Header{
		Type:           handshake.TypeCertificate,
		Length:         4,
		FragmentLength: 2,
	}
	completionHeader := baseHeader
	completionHeader.FragmentOffset = 2

	tests := []struct {
		name      string
		epoch     uint64
		header    handshake.Header
		alterData bool
	}{
		{
			name:   "cross epoch",
			epoch:  8,
			header: completionHeader,
		},
		{
			name:   "same low epoch bits",
			epoch:  1<<32 + 7,
			header: completionHeader,
		},
		{
			name:  "type mismatch",
			epoch: 7,
			header: func() handshake.Header {
				header := completionHeader
				header.Type = handshake.TypeClientHello

				return header
			}(),
		},
		{
			name:  "length mismatch",
			epoch: 7,
			header: func() handshake.Header {
				header := completionHeader
				header.Length = 5

				return header
			}(),
		},
		{
			name:  "out of bounds",
			epoch: 7,
			header: func() handshake.Header {
				header := completionHeader
				header.FragmentOffset = 3

				return header
			}(),
		},
		{
			name:      "conflicting duplicate",
			epoch:     7,
			header:    baseHeader,
			alterData: true,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			fragmentBuffer := New()
			base := marshalHandshakeContent(t, baseHeader)
			_, err := fragmentBuffer.Push(7, base)
			require.NoError(t, err)

			candidate := marshalHandshakeContent(t, test.header)
			if test.alterData {
				candidate[len(candidate)-1] = 1
			}
			_, err = fragmentBuffer.Push(test.epoch, candidate)
			assert.ErrorIs(t, err, dtlserrors.ErrInvalidPacket)
			assert.Equal(t, 2, fragmentBuffer.totalBufferSize)
			assert.Equal(t, 1, fragmentBuffer.totalFragmentCount)
			require.Len(t, fragmentBuffer.cache, 1)
			assert.Equal(t, base[handshake.HeaderLength:], fragmentBuffer.cache[0].segments[0].data)

			_, err = fragmentBuffer.Push(7, marshalHandshakeContent(t, completionHeader))
			require.NoError(t, err)
			content, epoch := fragmentBuffer.Pop()
			expectedHeader := baseHeader
			expectedHeader.FragmentLength = expectedHeader.Length
			assert.Equal(t, marshalHandshakeContent(t, expectedHeader), content)
			assert.Equal(t, uint64(7), epoch)
		})
	}
}

func TestFragmentBuffer_InvalidMetadataWithinBatchDoesNotCommit(t *testing.T) {
	fragmentBuffer := New()
	first := handshake.Header{
		Type:           handshake.TypeCertificate,
		Length:         4,
		FragmentLength: 2,
	}
	second := first
	second.Type = handshake.TypeClientHello
	second.FragmentOffset = 2

	_, err := fragmentBuffer.Push(7, marshalHandshakeContent(t, first, second))
	assert.ErrorIs(t, err, dtlserrors.ErrInvalidPacket)
	assert.Empty(t, fragmentBuffer.cache)
	assert.Zero(t, fragmentBuffer.totalBufferSize)
	assert.Zero(t, fragmentBuffer.totalFragmentCount)
}

// TestFragmentBuffer_OverlapWithinBatchMerges is the new-semantics successor
// of the old strict overlap rejection: agreeing overlapping fragments in one
// record assemble the message.
func TestFragmentBuffer_OverlapWithinBatchMerges(t *testing.T) {
	fragmentBuffer := New()
	first := handshake.Header{
		Type:           handshake.TypeCertificate,
		Length:         4,
		FragmentLength: 3,
	}
	second := first
	second.FragmentOffset = 2
	second.FragmentLength = 2

	_, err := fragmentBuffer.Push(7, marshalHandshakeContent(t, first, second))
	require.NoError(t, err)

	content, epoch := fragmentBuffer.Pop()
	require.NotNil(t, content)
	assert.Equal(t, uint64(7), epoch)
	expected := first
	expected.FragmentOffset = 0
	expected.FragmentLength = 4
	assert.Equal(t, marshalHandshakeContent(t, expected), content)
}

func TestFragmentBuffer_ExactDuplicateDoesNotConsumeResources(t *testing.T) {
	fragmentBuffer := New()
	headers := make([]handshake.Header, fragmentBufferMaxCount)
	for i := range headers {
		headers[i] = handshake.Header{
			Type:            handshake.TypeCertificate,
			MessageSequence: uint16(i), //nolint:gosec // The test count is bounded to 1000.
		}
	}
	content := marshalHandshakeContent(t, headers...)

	_, err := fragmentBuffer.Push(7, content)
	require.NoError(t, err)
	assert.Equal(t, fragmentBufferMaxCount, fragmentBuffer.totalFragmentCount)
	assert.Zero(t, fragmentBuffer.totalBufferSize)

	result, err := fragmentBuffer.Push(7, marshalHandshakeContent(t, headers[0]))
	require.NoError(t, err)
	assert.Equal(t, PushResult{}, result)
	assert.Equal(t, fragmentBufferMaxCount, fragmentBuffer.totalFragmentCount)
	assert.Zero(t, fragmentBuffer.totalBufferSize)
}

func TestFragmentBuffer_CountOverflowDoesNotCommit(t *testing.T) {
	fragmentBuffer := New()
	headers := make([]handshake.Header, fragmentBufferMaxCount+1)
	for i := range headers {
		headers[i] = handshake.Header{
			Type:            handshake.TypeCertificate,
			MessageSequence: uint16(i), //nolint:gosec // The test count is bounded to 1001.
		}
	}

	_, err := fragmentBuffer.Push(0, marshalHandshakeContent(t, headers...))
	assert.ErrorIs(t, err, dtlserrors.ErrFragmentBufferOverflow)
	assert.Empty(t, fragmentBuffer.cache)
	assert.Zero(t, fragmentBuffer.totalBufferSize)
	assert.Zero(t, fragmentBuffer.totalFragmentCount)
}

func TestFragmentBuffer_ClonesRetainedPayload(t *testing.T) {
	fragmentBuffer := New()
	content := marshalHandshakeContent(t, handshake.Header{
		Type:           handshake.TypeCertificate,
		Length:         1,
		FragmentLength: 1,
	})
	content[len(content)-1] = 0xaa
	expected := append([]byte{}, content...)

	_, err := fragmentBuffer.Push(7, content)
	require.NoError(t, err)
	content[len(content)-1] = 0xbb

	actual, epoch := fragmentBuffer.Pop()
	assert.Equal(t, expected, actual)
	assert.Equal(t, uint64(7), epoch)
}

func TestFragmentBuffer_RetransmitDetection(t *testing.T) {
	first := handshake.Header{Type: handshake.TypeCertificate, Length: 3, FragmentLength: 1}
	middle, last, whole, current := first, first, first, first
	middle.FragmentOffset, last.FragmentOffset = 1, 2
	whole.Length, current.MessageSequence = 1, 1
	start := PushResult{IsRetransmit: true, IsRetransmitStart: true}
	continuation := PushResult{IsRetransmit: true}
	tests := []struct {
		name     string
		headers  []handshake.Header
		expected PushResult
	}{
		{"old first fragment", []handshake.Header{first}, start},
		{"old middle fragment", []handshake.Header{middle}, continuation},
		{"old last fragment", []handshake.Header{last}, continuation},
		{"old unfragmented message", []handshake.Header{whole}, start},
		{"old first followed by old last", []handshake.Header{first, last}, start},
		{"old first followed by current", []handshake.Header{first, current}, start},
		{"old last followed by current", []handshake.Header{last, current}, continuation},
		{"current fragment", []handshake.Header{current}, PushResult{}},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			fragmentBuffer := New()
			fragmentBuffer.AdvanceTo(1)

			result, err := fragmentBuffer.Push(0, marshalHandshakeContent(t, test.headers...))
			require.NoError(t, err)
			assert.Equal(t, test.expected, result)
		})
	}
}

type fragmentSpec struct {
	header handshake.Header
	data   []byte
}

func marshalFragments(t *testing.T, specs ...fragmentSpec) []byte {
	t.Helper()

	var content []byte
	for _, spec := range specs {
		rawHeader, err := spec.header.Marshal()
		require.NoError(t, err)
		content = append(content, rawHeader...)
		content = append(content, spec.data...)
	}

	return content
}

func marshalHandshakeMessage(t *testing.T, header handshake.Header, body []byte) []byte {
	t.Helper()
	header.FragmentOffset = 0
	header.FragmentLength = uint32(len(body))
	rawHeader, err := header.Marshal()
	require.NoError(t, err)

	return append(rawHeader, body...)
}

func marshalHandshakeContent(t *testing.T, headers ...handshake.Header) []byte {
	t.Helper()

	var content []byte
	for i := range headers {
		rawHeader, err := headers[i].Marshal()
		require.NoError(t, err)
		content = append(content, rawHeader...)
		content = append(content, make([]byte, headers[i].FragmentLength)...)
	}

	return content
}

func withOffset(h handshake.Header, offset, length uint32) handshake.Header {
	h.FragmentOffset = offset
	h.FragmentLength = length

	return h
}

func fragmentSet(t *testing.T, template handshake.Header, body []byte, offsets, lengths []uint32) [][]byte {
	t.Helper()
	require.Len(t, offsets, len(lengths))
	var out [][]byte
	for i := range offsets {
		spec := fragmentSpec{
			header: withOffset(template, offsets[i], lengths[i]),
			data:   body[offsets[i] : offsets[i]+lengths[i]],
		}
		out = append(out, marshalFragments(t, spec))
	}

	return out
}

func pushAll(t *testing.T, buffer *FragmentBuffer, epoch uint64, records ...[]byte) error {
	t.Helper()
	for _, record := range records {
		if _, err := buffer.Push(epoch, record); err != nil {
			return err
		}
	}

	return nil
}

func shuffled(groups ...[][]byte) [][]byte {
	var all [][]byte
	for _, g := range groups {
		all = append(all, g...)
	}
	// Deterministic pseudo-shuffle (no rand dependency needed).
	for i := len(all) - 1; i > 0; i-- {
		j := (i*37 + 11) % (i + 1)
		all[i], all[j] = all[j], all[i]
	}

	return all
}

func mustPop(t *testing.T, buffer *FragmentBuffer) []byte {
	t.Helper()
	out, _ := buffer.Pop()

	return out
}
