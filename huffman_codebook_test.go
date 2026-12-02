package vorbis

import (
	"math"
	"testing"

	"github.com/jfreymuth/vorbis/task_support/taskcheck"
)

// These tests build small but fully legal Vorbis setup fragments (codebook
// definitions) and Huffman-coded symbol streams in memory, then check that
// the decoder reads them back exactly: which symbol comes out, how many bits
// were consumed, and what the successor fields look like from the same
// position. All expected values are computed with the independent bit writer
// and canonical codeword assignment in this file, never by calling into the
// decoder a second way.
//
// Branch map for the constructed entries:
//   - 1..8 bit codes  -> huffmanCode.Lookup fast path (256-entry table)
//   - 9+ bit codes    -> Lookup fallback: bit-by-bit walk of huffmanCode.tree
//   - ordered lengths -> codebook.ReadFrom "ordered" branch, incl. an empty group
//   - sparse lengths  -> codebook.ReadFrom "sparse" branch with unused entries
//   - lookup type 1/2 -> vector reconstruction, incl. sequenceP accumulation
//   - audio packet    -> residue type 1 driving codebook.DecodeVector through
//     the public Decoder.Decode, PCM compared against a dense reference book

// ---------- independent bit writer ----------

type bitWriter struct {
	data  []byte
	nbits int
}

// Write appends the n low bits of v, LSB first, like the Vorbis packer.
func (w *bitWriter) Write(v uint32, n uint) {
	for i := uint(0); i < n; i++ {
		if w.nbits%8 == 0 {
			w.data = append(w.data, 0)
		}
		if v>>i&1 != 0 {
			w.data[len(w.data)-1] |= 1 << uint(w.nbits%8)
		}
		w.nbits++
	}
}

// WriteCodeword appends a Huffman codeword; the first bit on the wire is the
// most significant codeword bit (the tree walk consumes bits in that order).
func (w *bitWriter) WriteCodeword(code uint32, length uint) {
	for i := length; i > 0; i-- {
		w.Write(code>>(i-1)&1, 1)
	}
}

// ---------- independent canonical codeword assignment ----------

// assignCodewords re-implements the canonical Vorbis codeword assignment:
// walking the entries in order, each used entry takes the numerically lowest
// codeword of its length that is still prefix-free. lengths[i] == 0 marks an
// unused (sparse) entry, which gets no codeword.
func assignCodewords(lengths []int) []uint32 {
	codes := make([]uint32, len(lengths))
	type prefix struct {
		code uint32
		len  int
	}
	var used []prefix
	for i, l := range lengths {
		if l <= 0 {
			continue
		}
		for code := uint32(0); ; code++ {
			conflict := false
			for _, p := range used {
				if p.len <= l {
					// an assigned codeword is a prefix of the candidate
					if code>>uint(l-p.len) == p.code {
						conflict = true
						break
					}
				} else {
					// the candidate is a prefix of an assigned codeword
					if p.code>>uint(p.len-l) == code {
						conflict = true
						break
					}
				}
			}
			if !conflict {
				codes[i] = code
				used = append(used, prefix{code, l})
				break
			}
		}
	}
	return codes
}

// ---------- codebook spec + setup fragment writer ----------

// bookSpec describes one codebook the way the test wants it encoded;
// writeCodebook turns it into a legal setup fragment.
type bookSpec struct {
	dims          uint32
	lengths       []int // per entry; 0 = unused entry (only legal when sparse)
	ordered       bool
	sparse        bool
	lookupType    uint32
	sequenceP     bool
	valueBits     uint
	minVal        float32
	deltaVal      float32
	multiplicands []uint32
}

func ilogRef(x int) uint {
	var r uint
	for x > 0 {
		r++
		x >>= 1
	}
	return r
}

// packVorbisFloat is the encoder side of float32Unpack for exactly
// representable values: f = mantissa * 2^(exponent-788).
func packVorbisFloat(f float32) uint32 {
	if f == 0 {
		return 0
	}
	neg := f < 0
	af := float64(f)
	if neg {
		af = -af
	}
	frac, exp := math.Frexp(af) // af = frac * 2^exp, frac in [0.5, 1)
	mantissa := uint32(frac * (1 << 21))
	word := mantissa | uint32(exp-21+788)<<21
	if neg {
		word |= 0x80000000
	}
	return word
}

// writeCodebook emits the exact bit layout codebook.ReadFrom parses.
func writeCodebook(w *bitWriter, spec *bookSpec) {
	w.Write(0x564342, 24) // "BCV" sync pattern
	w.Write(spec.dims, 16)
	n := len(spec.lengths)
	w.Write(uint32(n), 24)
	if spec.ordered {
		// Ordered form: initial length, then one group count per length.
		// A group count of 0 is legal and produces an empty length group.
		w.Write(1, 1)
		current := 0
		for _, l := range spec.lengths {
			if l > 0 {
				current = l
				break
			}
		}
		w.Write(uint32(current-1), 5)
		written := 0
		for written < n {
			num := 0
			for _, l := range spec.lengths {
				if l == current {
					num++
				}
			}
			w.Write(uint32(num), ilogRef(n-written))
			written += num
			current++
		}
	} else {
		w.Write(0, 1)
		if spec.sparse {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
		for _, l := range spec.lengths {
			if spec.sparse {
				if l == 0 {
					w.Write(0, 1) // unused entry flag
					continue
				}
				w.Write(1, 1)
			}
			w.Write(uint32(l-1), 5)
		}
	}
	w.Write(spec.lookupType, 4)
	if spec.lookupType != 0 {
		w.Write(packVorbisFloat(spec.minVal), 32)
		w.Write(packVorbisFloat(spec.deltaVal), 32)
		w.Write(uint32(spec.valueBits-1), 4)
		if spec.sequenceP {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
		for _, m := range spec.multiplicands {
			w.Write(m, spec.valueBits)
		}
	}
}

// lookup1ValuesRef mirrors the spec's lookup1_values with integer math.
func lookup1ValuesRef(entries, dim int) int {
	r := 0
	for powInt(r+1, dim) <= entries {
		r++
	}
	return r
}

func powInt(base, exp int) int {
	p := 1
	for i := 0; i < exp; i++ {
		p *= base
	}
	return p
}

// expectedValues computes the vector lookup table independently.
// In particular "last" is reset for every entry: sequenceP may only inherit
// from the previous dimension of the SAME vector, never across entries.
func expectedValues(spec *bookSpec) []float32 {
	n := len(spec.lengths)
	dim := int(spec.dims)
	out := make([]float32, n*dim)
	switch spec.lookupType {
	case 1:
		lv := lookup1ValuesRef(n, dim)
		for e := 0; e < n; e++ {
			last := float32(0)
			divisor := 1
			for i := 0; i < dim; i++ {
				off := (e / divisor) % lv
				v := float32(spec.multiplicands[off])*spec.deltaVal + spec.minVal + last
				out[e*dim+i] = v
				if spec.sequenceP {
					last = v
				}
				divisor *= lv
			}
		}
	case 2:
		for e := 0; e < n; e++ {
			last := float32(0)
			for i := 0; i < dim; i++ {
				v := float32(spec.multiplicands[e*dim+i])*spec.deltaVal + spec.minVal + last
				out[e*dim+i] = v
				if spec.sequenceP {
					last = v
				}
			}
		}
	}
	return out
}

func usedEntries(spec *bookSpec) []int {
	var out []int
	for i, l := range spec.lengths {
		if l > 0 {
			out = append(out, i)
		}
	}
	return out
}

// ---------- the three codebooks under test ----------

// specOrderedA uses the ordered length form and skips 9-bit codes entirely:
// the length-9 group is encoded with a count of 0 (an empty group) even
// though 10-bit codes exist. Entries 0..7 use 1..8-bit codes (fast table
// path in Lookup), entries 8..11 use 10-bit codes (tree-walk fallback).
// Entry id 0 is a legal 1-bit codeword and must decode to symbol 0.
func specOrderedA() *bookSpec {
	return &bookSpec{
		dims:    1,
		ordered: true,
		lengths: []int{1, 2, 3, 4, 5, 6, 7, 8, 10, 10, 10, 10},
	}
}

// specSparseB is unordered and sparse: entries 0 and 1 (among others) are
// unused, so the first actual entry number is 2, not 0. Entries 2, 5, 7 use
// short table-path codes (1, 2, 3 bits), entries 9 and 11 use tree-path codes
// (9 and 10 bits). It carries a lookup type 2 vector table with sequenceP,
// so dimension 1 of each vector inherits dimension 0 of the SAME vector.
func specSparseB() *bookSpec {
	lengths := make([]int, 12)
	lengths[2] = 1
	lengths[5] = 2
	lengths[7] = 3
	lengths[9] = 9
	lengths[11] = 10
	mult := make([]uint32, 12*2)
	// value = m*0.25 + 0.5, sequenceP adds the previous dimension's value
	mult[2*2+0], mult[2*2+1] = 1, 2   // entry 2  -> 0.75, 1.75
	mult[5*2+0], mult[5*2+1] = 3, 0   // entry 5  -> 1.25, 2.25
	mult[7*2+0], mult[7*2+1] = 0, 1   // entry 7  -> 0.50, 1.25
	mult[9*2+0], mult[9*2+1] = 2, 3   // entry 9  -> 1.00, 2.25
	mult[11*2+0], mult[11*2+1] = 4, 1 // entry 11 -> 1.50, 2.25
	return &bookSpec{
		dims: 2, sparse: true, lengths: lengths,
		lookupType: 2, sequenceP: true, valueBits: 3,
		minVal: 0.5, deltaVal: 0.25, multiplicands: mult,
	}
}

// specPlainC is an ordinary unordered, non-sparse book with only short
// table-path codes and a lookup type 1 vector table without sequenceP.
func specPlainC() *bookSpec {
	return &bookSpec{
		dims: 2, lengths: []int{1, 2, 3, 3},
		lookupType: 1, valueBits: 2,
		minVal: 0.5, deltaVal: 0.25,
		multiplicands: []uint32{1, 3}, // lookup1_values(4, 2) = 2
	}
}

// classBookSpec is the residue classbook used by the pipeline: two 1-bit
// entries, no vector lookup. Packets below only ever write entry 0 (class 0).
var classBookSpec = &bookSpec{dims: 1, lengths: []int{1, 1}}

// specDenseRef builds a dense codebook equivalent to the sparse book B: its
// k-th entry carries the vector of B's k-th used entry, and all of its codes
// are short enough for the fast table. A correct decoder must produce
// identical PCM from either book when fed the matching symbol sequence.
func specDenseRef(b *bookSpec) *bookSpec {
	used := usedEntries(b)
	ref := &bookSpec{
		dims: b.dims, lengths: []int{1, 2, 3, 4, 4},
		lookupType: b.lookupType, sequenceP: b.sequenceP,
		valueBits: b.valueBits, minVal: b.minVal, deltaVal: b.deltaVal,
	}
	for _, e := range used {
		for d := 0; d < int(b.dims); d++ {
			ref.multiplicands = append(ref.multiplicands, b.multiplicands[e*int(b.dims)+d])
		}
	}
	return ref
}

// ---------- spec self-checks (guard the fixtures themselves) ----------

// hasEmptyLengthGroup reports whether some length between the shortest and
// longest used lengths has no entries (an empty group in ordered form).
func hasEmptyLengthGroup(lengths []int) bool {
	min, max := 1<<30, 0
	count := map[int]int{}
	for _, l := range lengths {
		if l > 0 {
			count[l]++
			if l < min {
				min = l
			}
			if l > max {
				max = l
			}
		}
	}
	for l := min; l <= max; l++ {
		if count[l] == 0 {
			return true
		}
	}
	return false
}

// hasShortAndLongCodes reports whether the book mixes symbols the fast table
// can read directly (<= 8 bits) with symbols only the tree walk can read
// (9 bits or more).
func hasShortAndLongCodes(lengths []int) bool {
	short, long := false, false
	for _, l := range lengths {
		if l > 0 && l <= 8 {
			short = true
		}
		if l >= 9 {
			long = true
		}
	}
	return short && long
}

// ---------- symbol stream construction ----------

type opKind int

const (
	opScalar opKind = iota // DecodeScalar: expect symbol == entry
	opVector               // DecodeVector: expect per-dimension values
	opRaw                  // raw field of op.bits bits: expect op.val
)

type streamOp struct {
	kind  opKind
	entry int    // opScalar/opVector: raw entry id expected back
	bits  uint   // opRaw: field width
	val   uint32 // opRaw: expected field value
	// engineered edge cases, verified against the actual reader state
	wantByteEdgeEnd bool // codeword ends exactly on an 8-bit edge
	wantByteCross   bool // codeword spans a byte edge of the stream
	wantWordCross   bool // codeword spans a 64-bit edge of the reader buffer
	wantLowBits     bool // Lookup is entered with fewer than 8 buffered bits
}

// opStreamBuilder writes a symbol stream and records what the decoder should
// read back. It also simulates bitReader's buffer fill level so one case can
// be placed exactly where Lookup is entered with fewer than 8 buffered bits.
type opStreamBuilder struct {
	w           *bitWriter
	spec        *bookSpec
	codes       []uint32
	ops         []streamOp
	pos         int // bits written so far
	simBitsLeft uint
	rand        uint32
}

func (b *opStreamBuilder) simRefill() {
	for b.simBitsLeft <= 56 {
		b.simBitsLeft += 8
	}
}

// addRawField appends a raw field (split into <= 8-bit chunks) with a
// pseudo-random expected value.
func (b *opStreamBuilder) addRawField(bits uint) {
	for bits > 0 {
		n := bits
		if n > 8 {
			n = 8
		}
		b.rand = b.rand*1664525 + 1013904223
		v := (b.rand >> 8) & (1<<n - 1)
		b.w.Write(v, n)
		b.ops = append(b.ops, streamOp{kind: opRaw, bits: n, val: v})
		b.pos += int(n)
		// bitReader.read: refill only when the buffer holds fewer than n bits
		if b.simBitsLeft < n {
			b.simRefill()
		}
		b.simBitsLeft -= n
		bits -= n
	}
}

// addCodeword appends the codeword for entry and records the expected decode.
func (b *opStreamBuilder) addCodeword(entry int, vector bool, tag streamOp) {
	l := uint(b.spec.lengths[entry])
	b.w.WriteCodeword(b.codes[entry], l)
	tag.entry = entry
	tag.kind = opScalar
	if vector {
		tag.kind = opVector
	}
	b.ops = append(b.ops, tag)
	b.pos += int(l)
	// huffmanCode.Lookup: refill when fewer than 8 bits are buffered, then
	// consume bit by bit (Read1 refills again only at exactly 0 bits)
	if b.simBitsLeft < 8 {
		b.simRefill()
	}
	for i := uint(0); i < l; i++ {
		if b.simBitsLeft == 0 {
			b.simRefill()
		}
		b.simBitsLeft--
	}
}

// buildSymbolStream lays out the symbol stream for one codebook:
//  1. a sweep decoding every used entry (scalar and, for vector books,
//     DecodeVector), each followed by a raw successor field,
//  2. a codeword engineered to end exactly on an 8-bit edge,
//  3. a short codeword engineered to cross a byte edge,
//  4. a 9+ bit codeword engineered to cross a 64-bit reader-buffer edge,
//  5. a codeword read when Lookup's buffer holds fewer than 8 bits.
//
// Every engineered codeword is followed by a raw successor field read from
// the same position, which only matches if exactly the right number of bits
// was consumed.
func buildSymbolStream(spec *bookSpec, codes []uint32, withVectors bool) ([]byte, []streamOp, int) {
	b := &opStreamBuilder{w: &bitWriter{}, spec: spec, codes: codes, rand: 1}
	used := usedEntries(spec)

	// 1) sweep over all used entries, incl. raw entry id 0 where present
	widths := []uint{3, 5, 8, 1, 7, 4, 6, 2}
	for i, e := range used {
		b.addCodeword(e, withVectors && i%2 == 1, streamOp{})
		b.addRawField(widths[i%len(widths)])
	}

	// 2) codeword ending exactly on an 8-bit edge
	e := used[0]
	l := spec.lengths[e]
	b.addRawField(uint((8 - (b.pos+l)%8) % 8))
	b.addCodeword(e, false, streamOp{wantByteEdgeEnd: true})
	b.addRawField(5)

	// 3) short codeword (>= 2 bits) starting at bit 7 of a byte, so it
	//    crosses the byte edge
	short2 := -1
	for _, e := range used {
		if spec.lengths[e] >= 2 {
			short2 = e
			break
		}
	}
	if short2 >= 0 {
		b.addRawField(uint((7 - b.pos%8 + 8) % 8))
		b.addCodeword(short2, false, streamOp{wantByteCross: true})
		b.addRawField(5)
	}

	// 4) long codeword (>= 9 bits) crossing a 64-bit edge of the reader buffer
	longest, maxLen := -1, 0
	for _, e := range used {
		if spec.lengths[e] > maxLen {
			longest, maxLen = e, spec.lengths[e]
		}
	}
	if maxLen >= 9 {
		k := maxLen - 2 // start this many bits before the word edge
		m := (64 - k%64) % 64
		target := (b.pos/64)*64 + m
		for target < b.pos {
			target += 64
		}
		b.addRawField(uint(target - b.pos))
		b.addCodeword(longest, withVectors, streamOp{wantWordCross: true})
		b.addRawField(5)
	}

	// 5) codeword read with fewer than 8 bits left in Lookup's buffer
	if b.simBitsLeft >= 8 {
		b.addRawField(b.simBitsLeft - 4)
	}
	b.addCodeword(used[len(used)-1], false, streamOp{wantLowBits: true})
	b.addRawField(5)

	// pad so the reader's refill never hits EOF mid-op
	stream := append(b.w.data, make([]byte, 16)...)
	return stream, b.ops, b.pos
}

// runSymbolStream replays the stream through the real codebook and checks
// every recorded expectation against the actual reader state.
func runSymbolStream(c *taskcheck.C, name string, book *codebook, spec *bookSpec, stream []byte, ops []streamOp, values []float32, totalBits int) {
	r := newBitReader(stream)
	dim := int(spec.dims)
	for i, op := range ops {
		start := r.position*8 - int(r.bitsLeft)
		bitsLeft := r.bitsLeft
		switch op.kind {
		case opRaw:
			got := r.Read32(op.bits)
			c.Check(got == op.val, "%s op %d: successor field = %d, want %d (bit position drifted)", name, i, got, op.val)
		case opScalar, opVector:
			if op.kind == opScalar {
				got := book.DecodeScalar(r)
				c.Check(got == uint32(op.entry), "%s op %d: symbol = %d, want raw entry %d", name, i, got, op.entry)
			} else {
				got := book.DecodeVector(r)
				for d := 0; d < dim && d < len(got); d++ {
					c.Check(got[d] == values[op.entry*dim+d], "%s op %d: vector dim %d = %v, want %v", name, i, d, got[d], values[op.entry*dim+d])
				}
				c.Check(len(got) == dim, "%s op %d: vector length = %d, want %d", name, i, len(got), dim)
			}
			end := r.position*8 - int(r.bitsLeft)
			consumed := end - start
			c.Check(consumed == spec.lengths[op.entry], "%s op %d: consumed %d bits, want %d", name, i, consumed, spec.lengths[op.entry])
			if op.wantByteEdgeEnd {
				c.Check(end%8 == 0, "%s op %d: codeword should end on an 8-bit edge (end bit %d)", name, i, end)
			}
			if op.wantByteCross {
				c.Check(start/8 != (end-1)/8, "%s op %d: codeword should cross a byte edge (bits %d..%d)", name, i, start, end-1)
			}
			if op.wantWordCross {
				c.Check(start/64 != (end-1)/64, "%s op %d: codeword should cross a 64-bit buffer edge (bits %d..%d)", name, i, start, end-1)
			}
			if op.wantLowBits {
				c.Check(bitsLeft < 8, "%s op %d: Lookup should start with < 8 buffered bits, had %d", name, i, bitsLeft)
			}
		}
	}
	final := r.position*8 - int(r.bitsLeft)
	c.Check(final == totalBits, "%s: stream consumed to bit %d, want %d", name, final, totalBits)
}

// checkCodebook writes one codebook as a setup fragment, parses it back
// through the real codebook.ReadFrom, then verifies lookup values and the
// symbol stream.
func checkCodebook(c *taskcheck.C, name string, spec *bookSpec, withVectors bool) {
	w := &bitWriter{}
	writeCodebook(w, spec)

	var book codebook
	if err := book.ReadFrom(newBitReader(w.data)); err != nil {
		c.Check(false, "%s: codebook.ReadFrom failed: %v", name, err)
		return
	}
	c.Check(book.dimensions == spec.dims, "%s: dimensions = %d, want %d", name, book.dimensions, spec.dims)

	codes := assignCodewords(spec.lengths)

	var values []float32
	if spec.lookupType != 0 {
		values = expectedValues(spec)
		lenOK := len(book.values) == len(values)
		c.Check(lenOK, "%s: got %d lookup values, want %d", name, len(book.values), len(values))
		if lenOK {
			for i := range values {
				c.Check(book.values[i] == values[i], "%s: lookup value %d = %v, want %v (sequenceP may only inherit within one vector)", name, i, book.values[i], values[i])
			}
		}
	}

	stream, ops, totalBits := buildSymbolStream(spec, codes, withVectors)
	runSymbolStream(c, name, &book, spec, stream, ops, values, totalBits)
}

// ---------- full pipeline: setup header + audio packets through Decode ----------

func identHeader() []byte {
	h := []byte{1, 'v', 'o', 'r', 'b', 'i', 's'}
	h = append(h, 0, 0, 0, 0)          // vorbis version 0
	h = append(h, 1)                   // 1 channel
	h = append(h, 0x40, 0x1f, 0, 0)    // 8000 Hz
	h = append(h, make([]byte, 12)...) // bitrates unset
	h = append(h, 0x88)                // blocksizes 256/256
	h = append(h, 1)                   // framing
	return h
}

func commentHeader() []byte {
	// empty vendor string, zero comments
	return []byte{3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0}
}

// setupHeader builds a complete legal setup header around the given value
// book: [classbook, valueBook], one floor1 with a constant curve (multiplier
// 1, y = 255 -> inverseDBTable[255] = 1.0), one residue type 1 covering the
// whole spectrum, one mapping, one short-window mode.
func setupHeader(valueBook *bookSpec) []byte {
	w := &bitWriter{}
	w.Write(1, 8) // codebook count - 1 -> 2 codebooks
	writeCodebook(w, classBookSpec)
	writeCodebook(w, valueBook)
	w.Write(0, 6)  // time transform count - 1
	w.Write(0, 16) // time transform type (must be 0)
	w.Write(0, 6)  // floor count - 1
	w.Write(1, 16) // floor type 1
	w.Write(0, 5)  // floor1: zero partitions
	// floor1 class 0 (always present): dimension 1, no subclasses, no books
	w.Write(0, 3)    // dimension - 1
	w.Write(0, 2)    // subclasses
	w.Write(0, 8)    // subclass book -> unused
	w.Write(0, 2)    // multiplier - 1 -> 1
	w.Write(7, 4)    // rangebits -> xList = [0, 128]
	w.Write(0, 6)    // residue count - 1
	w.Write(1, 16)   // residue type 1
	w.Write(0, 24)   // begin
	w.Write(128, 24) // end: the whole 256/2 spectrum
	w.Write(63, 24)  // partition size - 1 -> 64
	w.Write(0, 6)    // classifications - 1 -> 1
	w.Write(0, 8)    // classbook
	w.Write(1, 3)    // cascade low bits: pass 0 only
	w.Write(0, 1)    // no cascade high bits
	w.Write(1, 8)    // class 0, pass 0 -> the value book
	w.Write(0, 6)    // mapping count - 1
	w.Write(0, 16)   // mapping type 0
	w.Write(0, 1)    // single submap
	w.Write(0, 1)    // no coupling
	w.Write(0, 2)    // reserved
	w.Write(0, 8)    // submap: unused byte
	w.Write(0, 8)    // submap: floor 0
	w.Write(0, 8)    // submap: residue 0
	w.Write(0, 6)    // mode count - 1
	w.Write(0, 1)    // blockflag: short window
	w.Write(0, 16)   // window type (must be 0)
	w.Write(0, 16)   // transform type (must be 0)
	w.Write(0, 8)    // mapping 0
	w.Write(1, 1)    // framing flag
	return append([]byte{5, 'v', 'o', 'r', 'b', 'i', 's'}, w.data...)
}

// audioPacket builds one audio packet: short window, floor1 nonzero with
// y = [255, 255] (constant 1.0 curve), then residue data: per partition one
// classword (class 0) followed by 32 vector codewords from the value book.
func audioPacket(valueBook *bookSpec, codes []uint32, seq []int) []byte {
	w := &bitWriter{}
	w.Write(0, 1) // packet type: audio
	// mode number: ilog(0) = 0 bits; short window: no window flags
	w.Write(1, 1)   // floor1: nonzero flag
	w.Write(255, 8) // floor y[0]
	w.Write(255, 8) // floor y[1]
	classCodes := assignCodewords(classBookSpec.lengths)
	i := 0
	for p := 0; p < 2; p++ { // 2 partitions of 64 samples, 32 vectors each
		w.WriteCodeword(classCodes[0], 1) // classword -> class 0
		for v := 0; v < 32; v++ {
			e := seq[i%len(seq)]
			i++
			w.WriteCodeword(codes[e], uint(valueBook.lengths[e]))
		}
	}
	return w.data
}

// decodeThroughPublicAPI runs the three headers and two copies of the same
// audio packet through the public Decoder and returns the second packet's
// PCM (the first packet only primes the overlap window).
func decodeThroughPublicAPI(c *taskcheck.C, name string, setup, packet []byte) ([]float32, bool) {
	var dec Decoder
	for i, h := range [][]byte{identHeader(), commentHeader(), setup} {
		if err := dec.ReadHeader(h); err != nil {
			c.Check(false, "%s: ReadHeader %d failed: %v", name, i, err)
			return nil, false
		}
	}
	if !dec.HeadersRead() {
		c.Check(false, "%s: headers not complete", name)
		return nil, false
	}
	pcm1, err := dec.Decode(packet)
	if err != nil {
		c.Check(false, "%s: first Decode failed: %v", name, err)
		return nil, false
	}
	c.Check(len(pcm1) == 0, "%s: first packet produced %d samples, want 0 (overlap priming)", name, len(pcm1))
	pcm2, err := dec.Decode(packet)
	if err != nil {
		c.Check(false, "%s: second Decode failed: %v", name, err)
		return nil, false
	}
	c.Check(len(pcm2) == 128, "%s: second packet produced %d samples, want 128", name, len(pcm2))
	return pcm2, true
}

// checkPipeline pushes the sparse book B through a real setup header and
// audio packets into the public Decode, and compares the actual PCM against
// a reference stream whose dense, all-short-code book must decode to the
// same vectors. Any misread symbol, bit count or entry numbering in book B
// makes the two streams diverge.
func checkPipeline(c *taskcheck.C) {
	valueBook := specSparseB()
	refBook := specDenseRef(valueBook)
	used := usedEntries(valueBook)
	if len(refBook.lengths) != len(used) {
		c.Check(false, "reference book entry count = %d, want %d", len(refBook.lengths), len(used))
		return
	}
	codesB := assignCodewords(valueBook.lengths)
	codesRef := assignCodewords(refBook.lengths)

	// 64 vectors per packet, cycling through every used entry so all codeword
	// lengths (1, 2, 3, 9, 10 bits) appear in the audio packet.
	var seqB, seqRef []int
	for i := 0; i < 64; i++ {
		seqB = append(seqB, used[i%len(used)])
		seqRef = append(seqRef, i%len(used))
	}
	packetB := audioPacket(valueBook, codesB, seqB)
	packetRef := audioPacket(refBook, codesRef, seqRef)

	pcmB, ok := decodeThroughPublicAPI(c, "sparse book", setupHeader(valueBook), packetB)
	if !ok {
		return
	}
	pcmRef, ok := decodeThroughPublicAPI(c, "dense reference", setupHeader(refBook), packetRef)
	if !ok {
		return
	}
	if len(pcmB) != len(pcmRef) {
		c.Check(false, "PCM length %d, want %d", len(pcmB), len(pcmRef))
		return
	}
	mismatch := -1
	nonzero := false
	for i := range pcmB {
		if pcmB[i] != 0 {
			nonzero = true
		}
		if pcmB[i] != pcmRef[i] && mismatch < 0 {
			mismatch = i
		}
	}
	if mismatch >= 0 {
		c.Check(false, "Decode PCM from the sparse codebook differs from the dense reference at sample %d (%v != %v)", mismatch, pcmB[mismatch], pcmRef[mismatch])
	} else {
		c.Check(true, "Decode PCM matches the dense reference")
	}
	c.Check(nonzero, "pipeline PCM is all zero; the comparison would be vacuous")
}

// ---------- test entry point ----------

func TestHuffmanCodebook(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Book A: ordered length table with an empty length group (no 9-bit
		// codes between the 8-bit and 10-bit groups), raw entry id 0 used,
		// table-path and tree-path symbols in the same book.
		a := specOrderedA()
		c.Check(hasEmptyLengthGroup(a.lengths), "book A: fixture lost its empty length group")
		c.Check(hasShortAndLongCodes(a.lengths), "book A: fixture must mix <=8-bit and >=9-bit codes")
		checkCodebook(c, "ordered-empty-group", a, false)

		// Book B: unordered + sparse, first actual entry number is 2 (not 0),
		// table-path and tree-path symbols, lookup type 2 with sequenceP.
		b := specSparseB()
		usedB := usedEntries(b)
		c.Check(usedB[0] != 0, "book B: first used entry = %d, want != 0", usedB[0])
		c.Check(hasShortAndLongCodes(b.lengths), "book B: fixture must mix <=8-bit and >=9-bit codes")
		checkCodebook(c, "sparse-first-nonzero", b, true)

		// Book C: plain unordered non-sparse book, lookup type 1 vectors.
		checkCodebook(c, "plain-lookup1", specPlainC(), true)

		// End to end: book B through the real setup header and audio packets
		// into the public Decode, PCM compared against a dense reference.
		checkPipeline(c)
	})
}
