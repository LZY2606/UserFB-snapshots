package chain

import (
	"encoding/binary"
	"errors"
)

// FrameHeaderSize is channelID (8 bytes) plus the big-endian uint64 index.
const FrameHeaderSize = ChannelIDSize + 8

// ErrMalformedFrame is returned when a teaching frame cannot be parsed.
var ErrMalformedFrame = errors.New("chain: malformed frame: need 8-byte channelID, 8-byte index and at least a 16-byte tag")

// MarshalFrame encodes the teaching wire frame:
//
//	channelID (8 bytes) || index (uint64 big endian) || ciphertext (GCM tag included)
//
// The frame carries no protocol version or length prefixes in this teaching
// app; every field is fixed width except the final ciphertext, which runs to
// the end of the buffer.
func MarshalFrame(channelID []byte, index uint64, sealed []byte) []byte {
	out := make([]byte, 0, FrameHeaderSize+len(sealed))
	out = append(out, channelID...)
	var idx [8]byte
	binary.BigEndian.PutUint64(idx[:], index)
	out = append(out, idx[:]...)
	out = append(out, sealed...)
	return out
}

// ParseFrame decodes a frame produced by MarshalFrame.
func ParseFrame(raw []byte) (channelID []byte, index uint64, sealed []byte, err error) {
	if len(raw) < FrameHeaderSize+GCMTagSize {
		return nil, 0, nil, ErrMalformedFrame
	}
	channelID = append([]byte(nil), raw[:ChannelIDSize]...)
	index = binary.BigEndian.Uint64(raw[ChannelIDSize:])
	sealed = append([]byte(nil), raw[FrameHeaderSize:]...)
	return channelID, index, sealed, nil
}
