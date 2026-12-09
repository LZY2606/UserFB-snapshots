// Copyright 2015, Joe Tsai. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE.md file.

package bzip2

import (
	"io"

	"github.com/dsnet/compress/internal"
	"github.com/dsnet/compress/internal/errors"
	"github.com/dsnet/compress/internal/prefix"
)

type Reader struct {
	InputOffset  int64 // Total number of bytes read from underlying io.Reader
	OutputOffset int64 // Total number of bytes emitted from Read

	rd       prefixReader
	err      error
	level    int    // The current compression level
	rdHdrFtr int    // Number of times we read the stream header and footer
	blkCRC   uint32 // CRC-32 IEEE of each block (as stored)
	endCRC   uint32 // Checksum of all blocks using bzip2's custom method

	crc crc
	mtf moveToFront
	bwt burrowsWheelerTransform
	rle rle1Stream

	// These fields are allocated with Reader and re-used later.
	treeSels []uint8
	codes1D  [maxNumTrees]prefix.PrefixCodes
	trees1D  [maxNumTrees]prefix.Decoder

	fuzzReader // Exported functionality when fuzz testing
}

type ReaderConfig struct {
	_ struct{} // Blank field to prevent unkeyed struct literals
}

func NewReader(r io.Reader, conf *ReaderConfig) (*Reader, error) {
	zr := new(Reader)
	zr.Reset(r)
	return zr, nil
}

func (zr *Reader) Reset(r io.Reader) error {
	*zr = Reader{
		rd: zr.rd,

		mtf: zr.mtf,
		bwt: zr.bwt,
		rle: zr.rle,

		treeSels: zr.treeSels,
		codes1D:  zr.codes1D,
		trees1D:  zr.trees1D,
	}
	zr.rd.Init(r)
	return nil
}

func (zr *Reader) Read(buf []byte) (int, error) {
	if len(buf) == 0 {
		return 0, nil
	}
	if zr.err != nil {
		return 0, zr.err
	}
	for {
		cnt, err := zr.rle.Read(buf)
		if err != rleDone && err != nil && zr.err == nil {
			zr.err = err
		}
		if cnt > 0 {
			zr.OutputOffset += int64(cnt)
			return cnt, nil
		}
		if zr.err != nil {
			return 0, zr.err
		}

		// Read the next chunk.
		zr.rd.Offset = zr.InputOffset
		func() {
			defer errors.Recover(&zr.err)
			if zr.rdHdrFtr%2 == 0 {
				// Check if we are already at EOF.
				if err := zr.rd.PullBits(1); err != nil {
					if err == io.ErrUnexpectedEOF && zr.rdHdrFtr > 0 {
						err = io.EOF // EOF is okay if we read at least one stream
					}
					errors.Panic(err)
				}

				// Read stream header.
				if zr.rd.ReadBitsBE64(16) != hdrMagic {
					panicf(errors.Corrupted, "invalid stream magic")
				}
				if ver := zr.rd.ReadBitsBE64(8); ver != 'h' {
					if ver == '0' {
						panicf(errors.Deprecated, "bzip1 format is not supported")
					}
					panicf(errors.Corrupted, "invalid version: %q", ver)
				}
				lvl := int(zr.rd.ReadBitsBE64(8)) - '0'
				if lvl < BestSpeed || lvl > BestCompression {
					panicf(errors.Corrupted, "invalid block size: %d", lvl*blockSize)
				}
				zr.level = lvl
				zr.rdHdrFtr++
			}
			// Decode and verify the next block. On success this arms the
			// delivery RLE stream for the verified block; on failure it panics
			// and no byte of the block reaches the Read caller.
			zr.decodeBlock(buf)
		}()
		if zr.InputOffset, err = zr.rd.Flush(); zr.err == nil {
			zr.err = err
		}
		if zr.err != nil {
			zr.err = errWrap(zr.err, errors.Corrupted)
			return 0, zr.err
		}
	}
}

func (zr *Reader) Close() error {
	if zr.err == io.EOF || zr.err == errClosed {
		zr.rle = rle1Stream{} // Make sure future reads fail
		zr.err = errClosed
		return nil
	}
	return zr.err // Return the persistent error
}

// decodeBlock decodes a single bzip2 block and verifies its block checksum
// before arming the delivery RLE stream. If any decode stage fails, the RLE1
// expansion is malformed, or the checksum mismatches, the function panics with
// an error that the Read caller recovers; in that case no byte of the block
// has ever been handed to the caller.
//
// verifyBuf is used as scratch while running the RLE1 verification pass; its
// contents are discarded (the same buffer is later reused for delivery).
func (zr *Reader) decodeBlock(verifyBuf []byte) {
	if magic := zr.rd.ReadBitsBE64(48); magic != blkMagic {
		if magic == endMagic {
			endCRC := uint32(zr.rd.ReadBitsBE64(32))
			if internal.GoFuzz {
				zr.updateChecksum(zr.rd.BitsRead()-32, zr.endCRC)
				endCRC = zr.endCRC // Suppress CRC failures
			}
			if zr.endCRC != endCRC {
				panicf(errors.Corrupted, "mismatching stream checksum")
			}
			zr.endCRC = 0
			zr.rd.ReadPads()
			zr.rdHdrFtr++
			zr.rle = rle1Stream{}
			return
		}
		panicf(errors.Corrupted, "invalid block or footer magic")
	}

	zr.crc.val = 0
	zr.blkCRC = uint32(zr.rd.ReadBitsBE64(32))
	if internal.GoFuzz {
		zr.updateChecksum(zr.rd.BitsRead()-32, 0) // Record offset only
	}
	if zr.rd.ReadBitsBE64(1) != 0 {
		panicf(errors.Deprecated, "block randomization is not supported")
	}

	// Read BWT related fields.
	ptr := int(zr.rd.ReadBitsBE64(24)) // BWT origin pointer

	// Read MTF related fields.
	var dictArr [256]uint8
	dict := dictArr[:0]
	bmapHi := uint16(zr.rd.ReadBits(16))
	for i := 0; i < 256; i, bmapHi = i+16, bmapHi>>1 {
		if bmapHi&1 > 0 {
			bmapLo := uint16(zr.rd.ReadBits(16))
			for j := 0; j < 16; j, bmapLo = j+1, bmapLo>>1 {
				if bmapLo&1 > 0 {
					dict = append(dict, uint8(i+j))
				}
			}
		}
	}

	// Step 1: Prefix encoding, streaming symbols directly into the
	// move-to-front / RLE2 decoder.
	zr.mtf.Init(dict, zr.level*blockSize)
	zr.decodePrefix(len(dict))

	// Step 2: Move-to-front transform and run-length encoding.
	buf := zr.mtf.vals

	// Step 3: Build the inverse BWT permutation. The origin pointer is
	// validated against the decoded block length.
	if ptr >= len(buf) {
		panicf(errors.Corrupted, "origin pointer (0x%06x) exceeds block size: %d", ptr, len(buf))
	}
	perm, start := zr.bwt.inversePerm(buf, ptr)

	// Step 4: Verify the block by walking the inverse BWT and running the
	// first RLE stage to completion while checksuming the plain block. The
	// walk feeds the RLE decoder directly, so the inverse-transformed block
	// never needs a separate buffer. This pass is the gate: the delivery
	// stream below is only armed after every stage and the block CRC agree.
	verifyWalk := &bwtWalk{src: buf, perm: perm, idx: start, left: len(buf)}
	zr.rle.Init(verifyWalk.next)
	for {
		cnt, err := zr.rle.Read(verifyBuf)
		if cnt > 0 {
			zr.crc.update(verifyBuf[:cnt])
		}
		if err == rleDone {
			break
		}
		if err != nil {
			errors.Panic(err)
		}
	}
	if internal.GoFuzz {
		zr.updateChecksum(-1, zr.crc.val) // Update with value
		zr.blkCRC = zr.crc.val            // Suppress CRC failures
	}
	if zr.blkCRC != zr.crc.val {
		panicf(errors.Corrupted, "mismatching block checksum")
	}
	zr.endCRC = (zr.endCRC<<1 | zr.endCRC>>31) ^ zr.blkCRC

	// Arm the delivery RLE stream with a fresh walk over the same verified
	// permutation and BWT string. Read now serves these bytes to the caller.
	deliveryWalk := &bwtWalk{src: buf, perm: perm, idx: start, left: len(buf)}
	zr.rle.Init(deliveryWalk.next)
}

// decodePrefix reads the prefix tree metadata and decodes the prefix-encoded
// symbol stream, feeding each symbol to the streaming MTF/RLE2 decoder.
func (zr *Reader) decodePrefix(numSyms int) {
	numSyms += 2 // Remove 0 symbol, add RUNA, RUNB, and EOF symbols
	if numSyms < 3 {
		panicf(errors.Corrupted, "not enough prefix symbols: %d", numSyms)
	}

	// Read information about the trees and tree selectors.
	var mtf internal.MoveToFront
	numTrees := int(zr.rd.ReadBitsBE64(3))
	if numTrees < minNumTrees || numTrees > maxNumTrees {
		panicf(errors.Corrupted, "invalid number of prefix trees: %d", numTrees)
	}
	numSels := int(zr.rd.ReadBitsBE64(15))
	if cap(zr.treeSels) < numSels {
		zr.treeSels = make([]uint8, numSels)
	}
	treeSels := zr.treeSels[:numSels]
	for i := range treeSels {
		sym, ok := zr.rd.TryReadSymbol(&decSel)
		if !ok {
			sym = zr.rd.ReadSymbol(&decSel)
		}
		if int(sym) >= numTrees {
			panicf(errors.Corrupted, "invalid prefix tree selector: %d", sym)
		}
		treeSels[i] = uint8(sym)
	}
	mtf.Decode(treeSels)
	zr.treeSels = treeSels

	// Initialize prefix codes. The code rows are sized to the block's actual
	// alphabet instead of the fixed maximum, so a fresh Reader for a small
	// block does not pay for the full 6*258 code array.
	for i := 0; i < numTrees; i++ {
		if cap(zr.codes1D[i]) < numSyms {
			zr.codes1D[i] = make(prefix.PrefixCodes, numSyms)
		} else {
			zr.codes1D[i] = zr.codes1D[i][:numSyms]
		}
	}
	zr.rd.ReadPrefixCodes(zr.codes1D[:numTrees], zr.trees1D[:numTrees])

	// Read prefix encoded symbols of compressed data and stream them into the
	// MTF/RLE2 stage.
	var tree *prefix.Decoder
	var blkLen, selIdx, numSymsRead int
	zr.mtf.decodeInit()
	for {
		if blkLen == 0 {
			blkLen = numBlockSyms
			if selIdx >= len(treeSels) {
				panicf(errors.Corrupted, "not enough prefix tree selectors")
			}
			tree = &zr.trees1D[treeSels[selIdx]]
			selIdx++
		}
		blkLen--
		sym, ok := zr.rd.TryReadSymbol(tree)
		if !ok {
			sym = zr.rd.ReadSymbol(tree)
		}

		if int(sym) == numSyms-1 {
			break // EOF marker
		}
		if int(sym) >= numSyms {
			panicf(errors.Corrupted, "invalid prefix symbol: %d", sym)
		}
		if numSymsRead >= zr.level*blockSize {
			panicf(errors.Corrupted, "number of prefix symbols exceeds block size")
		}
		numSymsRead++
		zr.mtf.decodeSymbol(uint16(sym))
	}
	zr.mtf.decodeFinish()
}
