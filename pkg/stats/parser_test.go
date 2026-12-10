// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"math/rand"
	"testing"

	"github.com/pion/rtp"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestParseHeaderEquivalence ensures the allocation-free parser agrees with
// rtp.Header.Unmarshal on accept/reject decisions and the header length, and
// that it extracts the same scalar fields.
func TestParseHeaderEquivalence(t *testing.T) {
	rng := rand.New(rand.NewSource(31415))
	for iter := 0; iter < 5000; iter++ {
		hdr := rtp.Header{
			Version:        2,
			Marker:         rng.Intn(2) == 0,
			PayloadType:    uint8(rng.Intn(128)), //nolint:gosec // G115
			SequenceNumber: uint16(rng.Uint32()), //nolint:gosec // G115
			Timestamp:      rng.Uint32(),
			SSRC:           rng.Uint32(),
		}
		switch rng.Intn(3) {
		case 1:
			n := rng.Intn(4)
			hdr.CSRC = make([]uint32, n)
			for i := range hdr.CSRC {
				hdr.CSRC[i] = rng.Uint32()
			}
		case 2:
			hdr.CSRC = []uint32{9}
			require.NoError(t, hdr.SetExtension(uint8(1+rng.Intn(13)), make([]byte, 1+rng.Intn(16)))) //nolint:gosec // G115
		}
		payload := make([]byte, rng.Intn(40))
		raw, err := rtp.Packet{Header: hdr, Payload: payload}.Marshal()
		require.NoError(t, err)

		var ref rtp.Header
		_, refErr := ref.Unmarshal(raw)
		got, gotErr := parseIncomingRTPHeader(raw)

		if refErr != nil {
			assert.Error(t, gotErr, "iter %d: parser accepted a packet rtp rejects", iter)
			continue
		}
		require.NoError(t, gotErr, "iter %d: parser rejected a valid packet", iter)
		assert.Equal(t, ref.MarshalSize(), got.headerLength, "iter %d header length", iter)
		assert.Equal(t, ref.SequenceNumber, got.sequenceNum, "iter %d sequence", iter)
		assert.Equal(t, ref.Timestamp, got.timestamp, "iter %d timestamp", iter)
		assert.Equal(t, ref.SSRC, got.ssrc, "iter %d ssrc", iter)
		assert.Equal(t, ref.Padding, got.padding, "iter %d padding", iter)
	}
}

// TestParseHeaderRejectsTruncated verifies short and truncated-extension
// packets are rejected rather than mis-measured.
func TestParseHeaderRejectsTruncated(t *testing.T) {
	valid, err := rtp.Packet{Header: rtp.Header{
		Version: 2, CSRC: []uint32{1, 2},
	}, Payload: []byte{1, 2, 3}}.Marshal()
	require.NoError(t, err)
	var fullHeader rtp.Header
	headerSize, err := fullHeader.Unmarshal(valid)
	require.NoError(t, err)
	require.Equal(t, 20, headerSize)

	// Anything shorter than the complete header must be rejected.
	for _, cut := range []int{0, 1, 11, 12, 15, headerSize - 1} {
		_, err := parseIncomingRTPHeader(valid[:cut])
		assert.Error(t, err, "truncated to %d must be rejected", cut)
	}
	// A full header with a shortened payload is still a valid header.
	parsed, err := parseIncomingRTPHeader(valid[:headerSize])
	require.NoError(t, err)
	assert.Equal(t, headerSize, parsed.headerLength)

	// Extension header present but its declared data extends past the buffer.
	ext := []byte{
		0x90, 0x60, 0x00, 0x01, // V=2,X=1,PT=96,seq=1
		0x00, 0x00, 0x00, 0x00, // timestamp
		0x00, 0x00, 0x00, 0x01, // ssrc
		0xBE, 0xDE, 0x00, 0x04, // one-byte ext profile, length = 4 words (16 B)
	}
	_, err = parseIncomingRTPHeader(ext) // only 16 bytes total, no extension data
	assert.Error(t, err)
}
