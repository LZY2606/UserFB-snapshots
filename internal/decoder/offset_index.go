package decoder

import (
	"math/bits"
)

// OffsetIndex is the set of data-section byte offsets referenced by the
// search tree. It is backed by a bitset indexed by byte offset, so a database
// with hundreds of thousands of networks costs one allocation of roughly
// dataSectionSize/8 bytes instead of a map with one growing bucket array per
// distinct target.
type OffsetIndex struct {
	bits  []uint64
	count int
}

// NewOffsetIndex returns an empty index large enough for offsets in
// [0, size). Add grows the backing word slice if an offset lies outside it.
func NewOffsetIndex(size uint) *OffsetIndex {
	return &OffsetIndex{bits: make([]uint64, size/64+1)}
}

// NewOffsetIndexFromMap builds an index from a map of offsets. It supports
// the map-based VerifyDataSection entry point used by tests and direct
// callers.
func NewOffsetIndexFromMap(offsets map[uint]struct{}) *OffsetIndex {
	index := &OffsetIndex{}
	for offset := range offsets {
		index.Add(offset)
	}
	return index
}

// Add records offset. Duplicate offsets are counted once.
func (s *OffsetIndex) Add(offset uint) {
	word := offset / 64
	if int(word) >= len(s.bits) {
		grown := make([]uint64, word+1)
		copy(grown, s.bits)
		s.bits = grown
	}
	mask := uint64(1) << (offset % 64)
	if s.bits[word]&mask == 0 {
		s.bits[word] |= mask
		s.count++
	}
}

// Has reports whether offset was recorded.
func (s *OffsetIndex) Has(offset uint) bool {
	word := offset / 64
	if int(word) >= len(s.bits) {
		return false
	}
	return s.bits[word]&(uint64(1)<<(offset%64)) != 0
}

// Len returns the number of distinct recorded offsets.
func (s *OffsetIndex) Len() int {
	return s.count
}

// ForEach invokes fn for every recorded offset in ascending order.
func (s *OffsetIndex) ForEach(fn func(offset uint)) {
	for wordIndex, word := range s.bits {
		for word != 0 {
			bitIndex := uint(bits.TrailingZeros64(word))
			fn(uint(wordIndex)*64 + bitIndex)
			word &= word - 1
		}
	}
}
