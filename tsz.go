// Package tsz implement time-series compression
/*

http://www.vldb.org/pvldb/vol8/p1816-teller.pdf

*/
package tsz

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"math/bits"
	"sync"
)

// ErrCorrupt is returned when a block contains a bit sequence the encoder
// could never have produced.
var ErrCorrupt = errors.New("tsz: corrupt block")

// Series is the basic series primitive
// you can concurrently put values, finish the stream, and create iterators
type Series struct {
	sync.Mutex

	// TODO(dgryski): timestamps in the paper are uint64
	T0  uint32
	t   uint32
	val float64

	bw       bstream
	leading  uint8
	trailing uint8
	finished bool

	tDelta uint32
}

// New series
func New(t0 uint32) *Series {
	s := Series{
		T0:      t0,
		leading: ^uint8(0),
	}

	// block header
	s.bw.writeBits(uint64(t0), 32)

	return &s

}

// Bytes value of the series stream
func (s *Series) Bytes() []byte {
	s.Lock()
	defer s.Unlock()
	return s.bw.bytes()
}

func finish(w *bstream) {
	// write an end-of-stream record
	w.writeBits(0x0f, 4)
	w.writeBits(0xffffffff, 32)
	w.writeBit(zero)
}

// Finish the series by writing an end-of-stream record
func (s *Series) Finish() {
	s.Lock()
	if !s.finished {
		finish(&s.bw)
		s.finished = true
	}
	s.Unlock()
}

// Push a timestamp and value to the series
func (s *Series) Push(t uint32, v float64) {
	s.Lock()
	defer s.Unlock()

	if s.t == 0 {
		// first point
		s.t = t
		s.val = v
		s.tDelta = t - s.T0
		s.bw.writeBits(uint64(s.tDelta), 14)
		s.bw.writeBits(math.Float64bits(v), 64)
		return
	}

	tDelta := t - s.t
	dod := int32(tDelta - s.tDelta)

	switch {
	case dod == 0:
		s.bw.writeBit(zero)
	case -63 <= dod && dod <= 64:
		s.bw.writeBits(0x02, 2) // '10'
		s.bw.writeBits(uint64(dod), 7)
	case -255 <= dod && dod <= 256:
		s.bw.writeBits(0x06, 3) // '110'
		s.bw.writeBits(uint64(dod), 9)
	case -2047 <= dod && dod <= 2048:
		s.bw.writeBits(0x0e, 4) // '1110'
		s.bw.writeBits(uint64(dod), 12)
	default:
		s.bw.writeBits(0x0f, 4) // '1111'
		s.bw.writeBits(uint64(dod), 32)
	}

	vDelta := math.Float64bits(v) ^ math.Float64bits(s.val)

	if vDelta == 0 {
		s.bw.writeBit(zero)
	} else {
		s.bw.writeBit(one)

		leading := uint8(bits.LeadingZeros64(vDelta))
		trailing := uint8(bits.TrailingZeros64(vDelta))

		// clamp number of leading zeros to avoid overflow when encoding
		if leading >= 32 {
			leading = 31
		}

		// TODO(dgryski): check if it's 'cheaper' to reset the leading/trailing bits instead
		if s.leading != ^uint8(0) && leading >= s.leading && trailing >= s.trailing {
			s.bw.writeBit(zero)
			s.bw.writeBits(vDelta>>s.trailing, 64-int(s.leading)-int(s.trailing))
		} else {
			s.leading, s.trailing = leading, trailing

			s.bw.writeBit(one)
			s.bw.writeBits(uint64(leading), 5)

			// Note that if leading == trailing == 0, then sigbits == 64.  But that value doesn't actually fit into the 6 bits we have.
			// Luckily, we never need to encode 0 significant bits, since that would put us in the other case (vdelta == 0).
			// So instead we write out a 0 and adjust it back to 64 on unpacking.
			sigbits := 64 - leading - trailing
			s.bw.writeBits(uint64(sigbits), 6)
			s.bw.writeBits(vDelta>>trailing, int(sigbits))
		}
	}

	s.tDelta = tDelta
	s.t = t
	s.val = v

}

// Iter lets you iterate over a series.  It is not concurrency-safe.
func (s *Series) Iter() *Iter {
	s.Lock()
	w := s.bw.clone()
	if !s.finished {
		finish(w)
	}
	s.Unlock()

	iter, _ := bstreamIterator(w)
	return iter
}

// Iter lets you iterate over a series.  It is not concurrency-safe.
type Iter struct {
	T0 uint32

	t   uint32
	val float64

	br       bstream
	leading  uint8
	trailing uint8
	haveSigs bool

	finished bool

	tDelta uint32
	err    error
}

func bstreamIterator(br *bstream) (*Iter, error) {

	br.count = 8
	br.pos = 0

	t0, err := br.readBits(32)
	if err != nil {
		return nil, truncErr(err)
	}

	return &Iter{
		T0: uint32(t0),
		br: *br,
	}, nil
}

// truncErr normalizes a read failure at the end of the input to
// io.ErrUnexpectedEOF: the block ended before its end-of-stream record,
// which means it was truncated rather than cleanly finished.
func truncErr(err error) error {
	if err == io.EOF {
		return io.ErrUnexpectedEOF
	}
	return err
}

// NewIterator for the series
func NewIterator(b []byte) (*Iter, error) {
	return bstreamIterator(newBReader(b))
}

// Next iteration of the series iterator
func (it *Iter) Next() bool {

	if it.err != nil || it.finished {
		return false
	}

	if it.t == 0 {
		// A block with no points at all contains just the end-of-stream
		// marker: 36 one-bits (0x0f + 0xffffffff) and at most 8 bits of
		// zero padding, so at most 44 bits in total.  A block with a point
		// needs at least 78 bits for the first timestamp/value pair, so
		// this case is unambiguous.
		if it.br.bitsRemaining() <= 44 && it.br.peekOnesThenZero(36) {
			it.finished = true
			return false
		}

		// read first t and v
		tDelta, err := it.br.readBits(14)
		if err != nil {
			it.err = truncErr(err)
			return false
		}
		v, err := it.br.readBits(64)
		if err != nil {
			it.err = truncErr(err)
			return false
		}

		it.tDelta = uint32(tDelta)
		it.t = it.T0 + it.tDelta
		it.val = math.Float64frombits(v)

		return true
	}

	// read delta-of-delta
	var d byte
	for i := 0; i < 4; i++ {
		d <<= 1
		bit, err := it.br.readBit()
		if err != nil {
			it.err = truncErr(err)
			return false
		}
		if bit == zero {
			break
		}
		d |= 1
	}

	var dod int32
	var sz uint
	switch d {
	case 0x00:
		// dod == 0
	case 0x02:
		sz = 7
	case 0x06:
		sz = 9
	case 0x0e:
		sz = 12
	case 0x0f:
		bits, err := it.br.readBits(32)
		if err != nil {
			it.err = truncErr(err)
			return false
		}

		// The encoder writes 0xffffffff only as the end-of-stream marker,
		// followed by one explicit zero bit and zero padding to the end of
		// the final byte.  (A data delta-of-delta of 0xffffffff would be
		// -1, which the encoder writes in a narrower form.)
		if bits == 0xffffffff {
			if it.br.bitsRemaining() == 0 {
				// Even the marker's trailing zero bit is missing: the
				// block was cut before the record was complete.
				it.err = io.ErrUnexpectedEOF
				return false
			}
			if !it.br.restIsZero() {
				it.err = ErrCorrupt
				return false
			}
			it.finished = true
			return false
		}

		dod = int32(bits)
		// The encoder picks the smallest form for every delta-of-delta, so
		// a value that fits a narrower form is impossible here.  (This also
		// rules out -1, hence 0xffffffff above must be the terminator.)
		if -2047 <= dod && dod <= 2048 {
			it.err = ErrCorrupt
			return false
		}
	default:
		// The encoder emits 0, 10, 110, 1110 or 1111; anything else is
		// an invalid prefix.
		it.err = ErrCorrupt
		return false
	}

	if sz != 0 {
		bits, err := it.br.readBits(int(sz))
		if err != nil {
			it.err = truncErr(err)
			return false
		}
		if bits > (1 << (sz - 1)) {
			bits = bits - (1 << sz)
		}
		dod = int32(bits)

		// Reject the ranges the encoder would have written in a narrower
		// form.  A 7-bit dod covers [-63,64] exhaustively, a 9-bit one
		// [-255,256] outside that, and a 12-bit one [-2047,2048] outside
		// the 9-bit range.
		var lo, hi int32
		switch sz {
		case 9:
			lo, hi = -63, 64
		case 12:
			lo, hi = -255, 256
		}
		if lo != 0 || hi != 0 {
			if lo <= dod && dod <= hi {
				it.err = ErrCorrupt
				return false
			}
		}
	}

	// commit the new timestamp only after the whole point has been read:
	// see the value section below.
	tDelta := it.tDelta + uint32(dod)
	newT := it.t + tDelta

	// read compressed value
	bit, err := it.br.readBit()
	if err != nil {
		it.err = truncErr(err)
		return false
	}

	newVal := it.val
	if bit == one {
		bit, err = it.br.readBit()
		if err != nil {
			it.err = truncErr(err)
			return false
		}
		freshHeader := false
		if bit == zero {
			// reuse leading/trailing zero bits
			if !it.haveSigs {
				// Nothing to reuse; the encoder never emits this
				// control bit before the first significant-bits header.
				it.err = ErrCorrupt
				return false
			}
		} else {
			bits, err := it.br.readBits(5)
			if err != nil {
				it.err = truncErr(err)
				return false
			}
			leading := uint8(bits)
			// The encoder clamps leading zeros to 31, so the 5-bit field
			// can be anything in 0..31; no additional check is needed.

			bits, err = it.br.readBits(6)
			if err != nil {
				it.err = truncErr(err)
				return false
			}
			mbits := uint8(bits)
			// 0 significant bits here means we overflowed and we actually need 64; see comment in encoder
			if mbits == 0 {
				mbits = 64
			}
			if uint16(leading)+uint16(mbits) > 64 {
				// Would leave a negative number of trailing bits.
				it.err = ErrCorrupt
				return false
			}
			it.leading = leading
			it.trailing = 64 - leading - mbits
			it.haveSigs = true
			freshHeader = true
		}

		mbits := int(64 - it.leading - it.trailing)
		bits, err := it.br.readBits(mbits)
		if err != nil {
			it.err = truncErr(err)
			return false
		}

		if freshHeader && mbits > 0 {
			// A freshly written header records the exact leading and
			// trailing zero counts of the delta, so both ends of the
			// significant field must be set.  (When leading was clamped
			// to 31 the true count may be higher, so only the low bit is
			// guaranteed.)
			if bits&1 == 0 {
				it.err = ErrCorrupt
				return false
			}
			if it.leading < 31 && (bits>>uint(mbits-1))&1 == 0 {
				it.err = ErrCorrupt
				return false
			}
		}

		vbits := math.Float64bits(it.val)
		vbits ^= (bits << it.trailing)
		newVal = math.Float64frombits(vbits)
	}

	// The point decodes cleanly: commit it.
	it.tDelta = tDelta
	it.t = newT
	it.val = newVal

	return true
}

// Values at the current iterator position
func (it *Iter) Values() (uint32, float64) {
	return it.t, it.val
}

// Err error at the current iterator position
func (it *Iter) Err() error {
	return it.err
}

type errMarshal struct {
	w   io.Writer
	r   io.Reader
	err error
}

func (em *errMarshal) write(t interface{}) {
	if em.err != nil {
		return
	}
	em.err = binary.Write(em.w, binary.BigEndian, t)
}

func (em *errMarshal) read(t interface{}) {
	if em.err != nil {
		return
	}
	em.err = binary.Read(em.r, binary.BigEndian, t)
}

// MarshalBinary implements the encoding.BinaryMarshaler interface
func (s *Series) MarshalBinary() ([]byte, error) {
	buf := new(bytes.Buffer)
	em := &errMarshal{w: buf}
	em.write(s.T0)
	em.write(s.leading)
	em.write(s.t)
	em.write(s.tDelta)
	em.write(s.trailing)
	em.write(s.val)
	bStream, err := s.bw.MarshalBinary()
	if err != nil {
		return nil, err
	}
	em.write(bStream)
	if em.err != nil {
		return nil, em.err
	}
	return buf.Bytes(), nil
}

// UnmarshalBinary implements the encoding.BinaryUnmarshaler interface
func (s *Series) UnmarshalBinary(b []byte) error {
	buf := bytes.NewReader(b)
	em := &errMarshal{r: buf}
	em.read(&s.T0)
	em.read(&s.leading)
	em.read(&s.t)
	em.read(&s.tDelta)
	em.read(&s.trailing)
	em.read(&s.val)
	outBuf := make([]byte, buf.Len())
	em.read(outBuf)
	err := s.bw.UnmarshalBinary(outBuf)
	if err != nil {
		return err
	}
	if em.err != nil {
		return em.err
	}
	return nil
}
