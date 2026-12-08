// Copyright 2019+ Klaus Post. All rights reserved.
// License information can be found in the LICENSE file.
// Based on work by Yann Collet, released under BSD License.

package zstd

import (
	"math"

	"github.com/klauspost/compress/huff0"
)

// history contains the information transferred between blocks.
type history struct {
	// Literal decompression
	huffTree *huff0.Scratch

	// Sequence decompression
	decoders      sequenceDecs
	recentOffsets [3]int

	// History buffer...
	b []byte

	// ignoreBuffer is meant to ignore a number of bytes
	// when checking for matches in history
	ignoreBuffer int

	windowSize int
	// decoded is the number of bytes decoded from the frame before the block
	// being started. It bounds how much history the ring must hold.
	decoded uint64
	// fcs is the frame content size, or fcsUnknown. It bounds how much the
	// frame can still produce.
	fcs   uint64
	error bool
	dict  *dict

	// ring backs b when streaming (see ensureBlockRing).
	// ext holds the part of the previous lap of ring still in the window,
	// which precedes b[0] in the stream; nil when b holds all history.
	// The previous lap is ring[extStart:extEnd].
	ring     []byte
	ext      []byte
	extStart int
	extEnd   int
}

// reset will reset the history to initial state of a frame.
// The history must already have been initialized to the desired size.
func (h *history) reset() {
	h.b = h.b[:0]
	h.decoded = 0
	h.fcs = fcsUnknown
	h.ext = nil
	h.extStart, h.extEnd = 0, 0
	h.ignoreBuffer = 0
	h.error = false
	h.recentOffsets = [3]int{1, 4, 8}
	h.decoders.freeDecoders()
	h.decoders = sequenceDecs{br: h.decoders.br}
	h.freeHuffDecoder()
	h.huffTree = nil
	h.dict = nil
	//printf("history created: %+v (l: %d, c: %d)", *h, len(h.b), cap(h.b))
}

func (h *history) freeHuffDecoder() {
	if h.huffTree != nil {
		if h.dict == nil || h.dict.litEnc != h.huffTree {
			huffDecoderPool.Put(h.huffTree)
			h.huffTree = nil
		}
	}
}

func (h *history) setDict(dict *dict) {
	if dict == nil {
		return
	}
	h.dict = dict
	h.decoders.litLengths = dict.llDec
	h.decoders.offsets = dict.ofDec
	h.decoders.matchLengths = dict.mlDec
	h.decoders.dict = dict.content
	h.recentOffsets = dict.offsets
	h.huffTree = dict.litEnc
}

// expireDict drops the dictionary from the sequence decoder when more than
// a window of the frame was decoded before the next block, as matches may
// only reach it until then.
func (h *history) expireDict(decoded uint64) {
	if decoded > uint64(h.windowSize) {
		h.decoders.dict = nil
	}
}

// historyRingGrowth is the factor the ring grows by when the decoded output
// needs more room. A large factor keeps the number of steps small, so the sum
// of all the ring allocations stays close to the final size of a large stream.
const historyRingGrowth = 16

// historyRingGrowthNoFCS is the minimum factor the ring grows by when a frame
// declares no content size and a window too large for the first-block cap.
// Nothing bounds what such a frame produces, so a small stream must not be
// able to make the ring jump to a window size on its own. Growing by this
// factor keeps the number of rebuilds small while the step from a full ring
// stays modest: at most about a fifth of the window.
const historyRingGrowthNoFCS = 4

// historyRingFirst is the most a frame's first block allocates past what it
// needs. A small frame with a huge declared window therefore pays at most this
// plus one block rather than the window, while a normal frame still reaches
// its final ring in one further step.
const historyRingFirst = 2 << 20

// ensureBlockRing makes room for the next block without moving history,
// as the reference decoder does. b is a prefix of ring capped to one block
// of space. When a block no longer fits, the data written so far becomes
// ext and writing restarts at the front of ring. ext is trimmed so the
// block space ahead of b never overlaps it; with ring sized to the history
// needed plus two blocks of space, b and ext together always hold a full
// window.
//
// Only min(window, decoded) bytes can still be referenced, so the ring is
// never larger than that: a frame header may declare a huge window while the
// frame decodes to a few KiB, and allocating the window up front would make
// such content cost hundreds of MiB.
func (h *history) ensureBlockRing() {
	// Room for the largest block plus the overrun of the fast copies.
	ringBlockSpace := min(h.windowSize, maxCompressedBlockSize) + compressedBlockOverAlloc
	maxSize := h.windowSize + 2*ringBlockSpace
	// History that can still be matched: the window, or everything decoded.
	keepMax := h.windowSize
	if h.decoded < uint64(keepMax) {
		keepMax = int(h.decoded)
	}
	need := keepMax + 2*ringBlockSpace
	// The frame cannot produce more than its declared content size, so the
	// ring never needs to exceed it; keep a little room past it for the block
	// space. A frame without a declared size has no such bound.
	sizeLimit := maxSize
	// The fcs+2*ringBlockSpace sum is kept below maxSize, so it cannot
	// overflow int or uint64.
	if h.fcs != fcsUnknown && h.fcs+uint64(2*ringBlockSpace) < uint64(maxSize) {
		sizeLimit = max(need, int(h.fcs)+2*ringBlockSpace)
	}
	// Growth keeps the sum of allocations close to the final ring for a
	// normal large stream; without a declared content size a huge declared
	// window must not be reached because of a small output, so grow slower.
	growth := historyRingGrowth
	if h.fcs == fcsUnknown && maxSize > need+historyRingFirst {
		growth = historyRingGrowthNoFCS
	}
	size := min(cap(h.ring), maxSize)
	switch {
	case cap(h.ring) == 0:
		// First block: a frame whose window is small enough is allocated whole,
		// as it always was. A larger window starts small, so a frame holding
		// little does not pay for a huge declared window; the next block grows
		// the ring geometrically. Wasted-page rounding made a larger first
		// allocation cost more than it saved on the legal samples.
		first := maxSize
		if maxSize > need+historyRingFirst {
			first = need + historyRingFirst
		}
		size = min(sizeLimit, first)
	case size < need:
		// Grow geometrically, so the allocations that build a large ring sum
		// to little more than the ring itself, and stop at what the frame can
		// still produce.
		next := need
		if size <= math.MaxInt/growth {
			next = max(next, growth*size)
		}
		size = min(sizeLimit, maxSize)
		if next < size {
			size = next
		}
	}
	pos := len(h.b)
	// Rebuild when there is no ring, the requested size does not fit, or b no
	// longer lives in the ring (it was appended to outside it).
	rebuild := cap(h.ring) < size || (pos > 0 && &h.b[0] != &h.ring[0])
	if rebuild {
		// The history in stream order is the previous lap (ext) followed by b.
		// Keep its newest keepMax bytes as the previous lap of the new ring.
		// A frame whose declared size the output already exceeded is rejected
		// by the block checks; clamp anyway so a short ring cannot panic.
		keep := min(len(h.ext)+pos, keepMax, size)
		if cap(h.ring) < size {
			h.ring = make([]byte, size)
		}
		h.ring = h.ring[:size]
		// b never lives in the ring here, so copying it cannot clobber ext;
		// copy ext first anyway, in case b was appended outside the ring and
		// the b copy would land on the ext source.
		if n := keep - min(keep, pos); n > 0 {
			copy(h.ring[size-keep:], h.ext[len(h.ext)-n:])
		}
		if n := min(keep, pos); n > 0 {
			copy(h.ring[size-n:], h.b[pos-n:])
		}
		h.extStart, h.extEnd = size-keep, size
		pos = 0
	} else if pos+ringBlockSpace > size {
		// Wrap: everything written this lap becomes the previous lap.
		h.extStart, h.extEnd = 0, pos
		pos = 0
	}
	h.ring = h.ring[:size]
	end := pos + ringBlockSpace
	h.b = h.ring[:pos:end]
	h.ext = nil
	if start := max(end, h.extStart); start < h.extEnd {
		h.ext = h.ring[start:h.extEnd]
	}
}

// append bytes to history without ever discarding anything.
func (h *history) appendKeep(b []byte) {
	h.b = append(h.b, b...)
}
