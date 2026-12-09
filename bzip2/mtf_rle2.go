// Copyright 2015, Joe Tsai. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE.md file.

package bzip2

import "github.com/dsnet/compress/internal/errors"

// moveToFront implements both the MTF and RLE stages of bzip2 at the same time.
// Any runs of zeros in the encoded output will be replaced by a sequence of
// RUNA and RUNB symbols are encode the length of the run.
//
// The RLE encoding used can actually be encoded to and decoded from using
// normal two's complement arithmetic. The methodology for doing so is below.
//
// Assuming the following:
//
//	num: The value being encoded by RLE encoding.
//	run: A sequence of RUNA and RUNB symbols represented as a binary integer,
//	where RUNA is the 0 bit, RUNB is the 1 bit, and least-significant RUN
//	symbols are at the least-significant bit positions.
//	cnt: The number of RUNA and RUNB symbols.
//
// Then the RLE encoding used by bzip2 has this mathematical property:
//
//	num+1 == (1<<cnt) | run
type moveToFront struct {
	dictBuf [256]uint8
	dictLen int

	vals    []byte
	syms    []uint16
	blkSize int

	// Streaming decoder state used by decodeInit/decodeSymbol/decodeFinish.
	decLastCnt uint
	decLastRun uint32
}

func (mtf *moveToFront) Init(dict []uint8, blkSize int) {
	if len(dict) > len(mtf.dictBuf) {
		panicf(errors.Internal, "alphabet too large")
	}
	copy(mtf.dictBuf[:], dict)
	mtf.dictLen = len(dict)
	mtf.blkSize = blkSize
}

func (mtf *moveToFront) Encode(vals []byte) (syms []uint16) {
	dict := mtf.dictBuf[:mtf.dictLen]
	syms = mtf.syms[:0]

	if len(vals) > mtf.blkSize {
		panicf(errors.Internal, "exceeded block size")
	}

	var lastNum uint32
	for _, val := range vals {
		// Normal move-to-front transform.
		var idx uint8 // Reverse lookup idx in dict
		for di, dv := range dict {
			if dv == val {
				idx = uint8(di)
				break
			}
		}
		copy(dict[1:], dict[:idx])
		dict[0] = val

		// Run-length encoding augmentation.
		if idx == 0 {
			lastNum++
			continue
		}
		if lastNum > 0 {
			for rc := lastNum + 1; rc != 1; rc >>= 1 {
				syms = append(syms, uint16(rc&1))
			}
			lastNum = 0
		}
		syms = append(syms, uint16(idx)+1)
	}
	if lastNum > 0 {
		for rc := lastNum + 1; rc != 1; rc >>= 1 {
			syms = append(syms, uint16(rc&1))
		}
	}
	mtf.syms = syms
	return syms
}

func (mtf *moveToFront) Decode(syms []uint16) (vals []byte) {
	mtf.decodeInit()
	for _, sym := range syms {
		mtf.decodeSymbol(sym)
	}
	mtf.decodeFinish()
	return mtf.vals
}

// decodeInit resets the streaming MTF/RLE2 decoder so that decodeSymbol can
// be driven one prefix symbol at a time (avoiding a materialized symbol slice
// on the Reader hot path).
func (mtf *moveToFront) decodeInit() {
	mtf.vals = mtf.vals[:0]
	mtf.decLastCnt = 0
	mtf.decLastRun = 0
}

// growVals ensures that mtf.vals has room for n bytes and grows the backing
// array by doubling. The runtime append growth strategy grows large slices by
// only ~1.25x, so the sum of all discarded backing arrays (which counts toward
// cumulative allocation) is several times the final size; doubling keeps that
// churn close to twice the final size.
func (mtf *moveToFront) growVals(n int) {
	if cap(mtf.vals) >= n {
		return
	}
	nc := cap(mtf.vals)
	if nc == 0 {
		nc = 64
	}
	for nc < n {
		nc *= 2
	}
	nv := make([]byte, len(mtf.vals), nc)
	copy(nv, mtf.vals)
	mtf.vals = nv
}

func (mtf *moveToFront) decodeAppend(b byte) {
	if len(mtf.vals) == cap(mtf.vals) {
		mtf.growVals(len(mtf.vals) + 1)
	}
	mtf.vals = append(mtf.vals, b)
}

// decodeSymbol processes a single prefix symbol, appending the inverse
// MTF/RLE2 result (the BWT-transformed block) to mtf.vals.
func (mtf *moveToFront) decodeSymbol(sym uint16) {
	dict := mtf.dictBuf[:mtf.dictLen]

	// Run-length encoding augmentation.
	if sym < 2 {
		mtf.decLastRun |= uint32(sym) << mtf.decLastCnt
		mtf.decLastCnt++
		return
	}
	if mtf.decLastCnt > 0 {
		cnt := int((1<<mtf.decLastCnt)|mtf.decLastRun) - 1
		if len(mtf.vals)+cnt > mtf.blkSize || mtf.decLastCnt > 24 {
			panicf(errors.Corrupted, "run-length decoding exceeded block size")
		}
		mtf.growVals(len(mtf.vals) + cnt)
		oldLen := len(mtf.vals)
		mtf.vals = mtf.vals[:oldLen+cnt]
		for i := oldLen; i < oldLen+cnt; i++ {
			mtf.vals[i] = dict[0]
		}
		mtf.decLastCnt, mtf.decLastRun = 0, 0
	}

	// Normal move-to-front transform.
	val := dict[sym-1] // Forward lookup val in dict
	copy(dict[1:], dict[:sym-1])
	dict[0] = val

	if len(mtf.vals) >= mtf.blkSize {
		panicf(errors.Corrupted, "run-length decoding exceeded block size")
	}
	mtf.decodeAppend(val)
}

// decodeFinish flushes a trailing RUNA/RUNB run.
func (mtf *moveToFront) decodeFinish() {
	if mtf.decLastCnt == 0 {
		return
	}
	dict := mtf.dictBuf[:mtf.dictLen]
	cnt := int((1<<mtf.decLastCnt)|mtf.decLastRun) - 1
	if len(mtf.vals)+cnt > mtf.blkSize || mtf.decLastCnt > 24 {
		panicf(errors.Corrupted, "run-length decoding exceeded block size")
	}
	mtf.growVals(len(mtf.vals) + cnt)
	oldLen := len(mtf.vals)
	mtf.vals = mtf.vals[:oldLen+cnt]
	for i := oldLen; i < oldLen+cnt; i++ {
		mtf.vals[i] = dict[0]
	}
}
