package mkvparse

import (
	"io"
)

func readVarInt(reader io.Reader) (int64, int64, bool, error) {
	return readVarIntRaw(reader, true)
}

// readVarIntRaw reads an EBML variable-length integer.
//
// When doMask is true the length-marker bits of the first byte are stripped
// (size field mode); when false the raw encoded value, including the marker
// bits, is returned (element ID mode, matching the ElementID constants).
//
// All bytes of the VINT are read with io.ReadFull semantics so that readers
// which return short reads (e.g. one byte at a time) cannot desynchronise the
// stream.
func readVarIntRaw(reader io.Reader, doMask bool) (int64, int64, bool, error) {
	var first [1]byte
	if _, err := io.ReadFull(reader, first[:]); err != nil {
		return -1, -1, false, err
	}

	b0 := first[0]
	length, mask, allMask, ok := vintEncoding(b0)
	if !ok {
		return -1, -1, false, malformedError("invalid varint length: first byte 0x%02x has no length marker", b0)
	}

	var rest [7]byte
	if length > 1 {
		if _, err := io.ReadFull(reader, rest[:length-1]); err != nil {
			return -1, -1, false, err
		}
	}

	var result uint64
	if doMask {
		result = uint64(b0 & mask)
	} else {
		result = uint64(b0)
	}
	for i := 0; i < length-1; i++ {
		result = (result << 8) | uint64(rest[i])
	}

	// The all-ones encoding marks an unknown/infinite length for size fields.
	allOne := result == allMask
	return int64(result), int64(length), allOne, nil
}

// vintEncoding reports the VINT length (1..8), the mask covering the payload
// bits of the first byte and the mask of all payload bits for that length.
func vintEncoding(b byte) (length int, firstMask byte, allMask uint64, ok bool) {
	switch {
	case b&0x80 != 0:
		return 1, 0x7f, 0x7f, true
	case b&0x40 != 0:
		return 2, 0x3f, 0x3fff, true
	case b&0x20 != 0:
		return 3, 0x1f, 0x1fffff, true
	case b&0x10 != 0:
		return 4, 0x0f, 0x0fffffff, true
	case b&0x08 != 0:
		return 5, 0x07, 0x07ffffffff, true
	case b&0x04 != 0:
		return 6, 0x03, 0x03ffffffffff, true
	case b&0x02 != 0:
		return 7, 0x01, 0x01ffffffffffff, true
	case b&0x01 != 0:
		return 8, 0x00, 0x00ffffffffffffff, true
	default:
		return 0, 0, 0, false
	}
}

// readElementID reads and validates an EBML element ID.
func readElementID(reader io.Reader) (ElementID, int64, error) {
	rawID, count, _, err := readVarIntRaw(reader, false)
	if err != nil {
		return 0, count, err
	}
	if count > 4 {
		return 0, count, malformedError("element ID is %d bytes long, the maximum is 4", count)
	}
	if isReservedElementID(ElementID(rawID), count) {
		return 0, count, malformedError("reserved element ID 0x%x", rawID)
	}
	return ElementID(rawID), count, nil
}

// isReservedElementID reports the all-zero and all-one reserved ID encodings
// for a VINT of the given length. Element IDs are decoded in raw (marker
// inclusive) mode, so the all-one patterns are the marker bit plus all
// payload bits set: FF, 7FFF, 3FFFFF, 1FFFFFFF.
func isReservedElementID(id ElementID, length int64) bool {
	if id == 0 {
		return true
	}
	switch length {
	case 1:
		return id == 0xFF
	case 2:
		return id == 0x7FFF
	case 3:
		return id == 0x3FFFFF
	case 4:
		return id == 0x1FFFFFFF
	default:
		return false
	}
}
