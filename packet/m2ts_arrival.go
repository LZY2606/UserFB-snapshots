/*
MIT License

Copyright 2016 Comcast Cable Communications Management, LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package packet

import (
	"encoding/binary"
	"errors"
	"io"
)

// M2TS packet framing constants. A BDAV M2TS record is a four byte arrival
// timestamp prefix followed by a plain 188 byte transport stream packet.
const (
	// M2TSPrefixSize is the size in bytes of the M2TS arrival timestamp
	// prefix that precedes each transport stream packet.
	M2TSPrefixSize = 4
	// M2TSRecordSize is the size in bytes of a complete M2TS record:
	// the arrival timestamp prefix plus one transport stream packet.
	M2TSRecordSize = M2TSPrefixSize + PacketSize
	// m2tsATSMask keeps the low 30 bits of a prefix word, i.e. the
	// 27 MHz arrival timestamp.
	m2tsATSMask = 1<<30 - 1
	// m2tsATSMod is the modulus of the 30 bit arrival timestamp.
	m2tsATSMod = 1 << 30
	// m2tsSyncConfirmations is the number of consecutive 192 byte
	// spaced sync positions that must confirm during realignment.
	m2tsSyncConfirmations = 3
	// m2tsLookback is how many consumed bytes stay buffered behind the
	// current position, enough to recover a boundary shifted backwards by
	// a deleted byte anywhere in the previous record.
	m2tsLookback = M2TSRecordSize - 1
)

var (
	// ErrM2TSAlignment is returned when a valid M2TS record cannot be
	// located inside the caller supplied realignment budget.
	ErrM2TSAlignment = errors.New("packet: M2TS stream realignment failed")
	// ErrM2TSTruncated is returned when the stream ends in the middle of
	// an M2TS record. It is distinct from a clean io.EOF at a boundary.
	ErrM2TSTruncated = errors.New("packet: truncated M2TS record at end of stream")
)

// ArrivalPacket is one delivered M2TS record. PrefixBytes holds the four raw
// prefix bytes; CopyPermission and ArrivalTime are their decoded fields. The
// prefix is transport framing, not stream data: it is never interpreted as a
// PCR or timestamp and is never written into Packet.
//
// Packet is the ordinary 188 byte transport stream packet, identical to what
// the plain TS code paths produce. Offset is the position of the first byte
// of the prefix relative to the start of the underlying reader, zero for the
// first record. Generation is the clock generation the arrival timestamp
// belongs to, starting at one; GenerationStart marks the first packet of a
// generation.
type ArrivalPacket struct {
	PrefixBytes     [M2TSPrefixSize]byte
	CopyPermission  byte
	ArrivalTime     uint32
	Packet          Packet
	Offset          int64
	Generation      int
	GenerationStart bool
}

// M2TSReader reads M2TS (BDAV) records: a four byte big endian prefix (two
// copy permission bits and a 30 bit, 27 MHz arrival timestamp) followed by a
// 188 byte transport stream packet. It maintains clock generations over the
// arrival timestamps and can resynchronize to the 192 byte record framing
// after physical damage.
//
// The first packet establishes a generation and its own arrival tick. A
// later packet stays in the generation only when its 30 bit modular delta is
// a narrow non-negative forward distance (zero and timestamp wrap included):
// a delta in the modular half space, a backwards move, or a delta larger than
// the configured maximum positive jump closes the generation. When the
// physical alignment and the transport stream packet are still valid, that
// packet starts the new generation and is delivered directly; only a damaged
// physical boundary triggers bounded realignment. A previous generation's
// accumulated time is never associated with later packets.
//
// Realignment searches one record back (so a deleted byte is recoverable)
// through the configured forward budget for a candidate where at least three
// sync bytes appear 192 bytes apart with plausible prefix steps; a sync byte
// floating in payload cannot satisfy that and never causes a false
// realignment. Half packets and tentative prefixes are consumed internally,
// never delivered. Buffered data stays bounded by the fixed confirmation
// window plus the one record lookback, regardless of the budget.
//
// M2TSReader is not safe for concurrent use.
type M2TSReader struct {
	buf        m2tsBuffer
	maxJump    uint32
	budget     int64
	offset     int64
	generation int
	havePrev   bool
	prevATS    uint32
}

// NewM2TSReader returns an M2TSReader over r. maxPositiveJump is the largest
// acceptable non-negative arrival timestamp delta in 27 MHz ticks; larger
// forward deltas close the current clock generation. realignBudget bounds,
// in bytes, how far ahead of a damaged boundary the reader may scan while
// locating the next valid record. The underlying reader may return data in
// arbitrarily small fragments.
func NewM2TSReader(r io.Reader, maxPositiveJump uint32, realignBudget int64) *M2TSReader {
	if realignBudget < 0 {
		realignBudget = 0
	}
	return &M2TSReader{
		buf: m2tsBuffer{
			r:    r,
			data: make([]byte, 0, m2tsLookback+m2tsSyncConfirmations*M2TSRecordSize),
		},
		maxJump: maxPositiveJump,
		budget:  realignBudget,
	}
}

// Read returns the next M2TS record. A clean end of stream at a record
// boundary returns io.EOF; a stream that ends inside a record returns
// ErrM2TSTruncated. ErrM2TSAlignment means physical damage could not be
// repaired within the realignment budget. A record is returned only with a
// nil error.
func (m *M2TSReader) Read() (*ArrivalPacket, error) {
	for {
		recOff := m.offset
		rec, err := m.buf.peek(M2TSRecordSize)
		if err != nil {
			if err == io.EOF {
				return nil, io.EOF
			}
			if err == io.ErrUnexpectedEOF {
				return nil, ErrM2TSTruncated
			}
			return nil, err
		}

		if m.havePrev && !m.validPrefix(rec) {
			// The clock generation is over. When the physical framing is
			// still intact this record itself starts the new generation and
			// is delivered immediately; only a damaged boundary triggers
			// bounded realignment.
			if rec[M2TSPrefixSize] == SyncByte {
				return m.deliver(recOff, rec, true), nil
			}
			if err := m.realign(); err != nil {
				return nil, err
			}
			continue
		}

		// The first packet of a generation must sit on a transport stream
		// sync byte; anything else means the boundary is damaged.
		if rec[M2TSPrefixSize] != SyncByte {
			if err := m.realign(); err != nil {
				return nil, err
			}
			continue
		}
		return m.deliver(recOff, rec, !m.havePrev), nil
	}
}

// Offset returns the number of bytes consumed from the underlying reader,
// i.e. the position at which the next record's prefix would begin.
func (m *M2TSReader) Offset() int64 { return m.offset }

// Generation returns the clock generation the next delivered packet will
// belong to. It is zero before the first record and increments whenever a
// generation closes.
func (m *M2TSReader) Generation() int { return m.generation }

// validPrefix reports whether the prefix on rec is an acceptable continuation
// of the current clock generation: the 30 bit modular delta is a narrow
// non-negative forward distance, never past the modular half space.
func (m *M2TSReader) validPrefix(rec []byte) bool {
	ats := decodeATS(rec)
	delta := (ats - m.prevATS) & m2tsATSMask
	return delta < m2tsATSMod/2 && delta <= m.maxJump
}

// deliver consumes the peeked record, updates generation state and hands a
// complete ArrivalPacket to the caller.
func (m *M2TSReader) deliver(recOff int64, rec []byte, newGeneration bool) *ArrivalPacket {
	ap := &ArrivalPacket{Offset: recOff}
	copy(ap.PrefixBytes[:], rec[:M2TSPrefixSize])
	word := binary.BigEndian.Uint32(ap.PrefixBytes[:])
	ap.CopyPermission = byte(word >> 30)
	ap.ArrivalTime = word & m2tsATSMask
	copy(ap.Packet[:], rec[M2TSPrefixSize:])

	if newGeneration {
		m.generation++
		ap.GenerationStart = true
	}
	ap.Generation = m.generation

	m.prevATS = ap.ArrivalTime
	m.havePrev = true
	m.offset += M2TSRecordSize
	m.buf.consume(M2TSRecordSize)
	return ap
}

// realign locates the next valid record boundary. The scan reaches one
// record back, so a byte deleted from the previous frame is recoverable, and
// extends forward no further than the configured budget. A candidate is
// accepted only when three transport stream sync bytes sit 192 bytes apart
// and the intervening prefixes take plausible arrival timestamp steps. On
// success the reader is positioned at the new prefix, ready for the new
// clock generation to start on the next Read; no tentative data has been
// delivered.
func (m *M2TSReader) realign() error {
	first := m.offset - m2tsLookback
	if first < 0 {
		first = 0
	}
	last := m.offset + m.budget
	window := m2tsSyncConfirmations * M2TSRecordSize
	for p := first; p <= last; p++ {
		// Retain at most one record behind the candidate, enough for the
		// backward seek a deleted byte requires, and slide the bounded
		// window forward as candidates advance.
		floor := p - m2tsLookback
		if floor < 0 {
			floor = 0
		}
		win, err := m.buf.scanWindow(p, floor, window)
		if err != nil {
			if err == io.EOF || err == io.ErrUnexpectedEOF {
				return ErrM2TSAlignment
			}
			return err
		}
		if candidateConfirmed(win, m.maxJump) {
			// Publish the generation change at the new alignment point.
			m.buf.seek(p)
			m.offset = p
			m.havePrev = false
			return nil
		}
	}
	return ErrM2TSAlignment
}

// candidateConfirmed checks a candidate window beginning at the candidate
// prefix: three sync bytes spaced M2TSRecordSize apart, with each consecutive
// prefix arrival timestamp taking a narrow non-negative modular step (zero
// and wrap allowed), pairwise so small per-record steps cannot accumulate
// into a rejection.
func candidateConfirmed(win []byte, maxJump uint32) bool {
	var prevATS uint32
	for k := 0; k < m2tsSyncConfirmations; k++ {
		base := k * M2TSRecordSize
		if win[base+M2TSPrefixSize] != SyncByte {
			return false
		}
		ats := decodeATS(win[base:])
		if k > 0 {
			delta := (ats - prevATS) & m2tsATSMask
			if delta >= m2tsATSMod/2 || delta > maxJump {
				return false
			}
		}
		prevATS = ats
	}
	return true
}

// decodeATS extracts the 30 bit arrival timestamp from a peeked record.
func decodeATS(rec []byte) uint32 {
	return binary.BigEndian.Uint32(rec[:M2TSPrefixSize]) & m2tsATSMask
}

// m2tsBuffer is a bounded sliding window over an arbitrary io.Reader. It
// refills through arbitrarily fragmented reads. Consumed bytes are retained
// for at most m2tsLookback bytes so realignment can recover a boundary shifted
// backwards by a deleted byte; the window never grows past the lookback plus
// the fixed confirmation window.
type m2tsBuffer struct {
	r    io.Reader
	data []byte // buffered bytes covering absolute offsets [low, low+len)
	low  int64
	pos  int64 // absolute offset of the first unconsumed byte
	eof  bool
}

// peek returns the next n unconsumed bytes without consuming them.
func (b *m2tsBuffer) peek(n int) ([]byte, error) {
	if err := b.fill(b.pos, n); err != nil {
		return nil, err
	}
	start := int(b.pos - b.low)
	return b.data[start : start+n], nil
}

// scanWindow returns n bytes starting at absolute offset abs, sliding the
// retained window so no byte below floor stays buffered. floor must not be
// greater than abs. With the stream exhausted it returns io.EOF when nothing
// remains and io.ErrUnexpectedEOF when only a partial window remains.
func (b *m2tsBuffer) scanWindow(abs, floor int64, n int) ([]byte, error) {
	b.retain(floor)
	if err := b.fill(abs, n); err != nil {
		return nil, err
	}
	start := int(abs - b.low)
	return b.data[start : start+n], nil
}

// retain drops buffered bytes below absolute offset floor, keeping the rest
// contiguous at the start of the slice.
func (b *m2tsBuffer) retain(floor int64) {
	if floor <= b.low {
		return
	}
	drop := int(floor - b.low)
	copy(b.data, b.data[drop:])
	b.data = b.data[:len(b.data)-drop]
	b.low = floor
}

// fill blocks until the n bytes starting at absolute offset abs are buffered,
// refilling through fragmented reads, retaining at most m2tsLookback bytes
// ahead of the requested start and growing only to the fixed window size.
func (b *m2tsBuffer) fill(abs int64, n int) error {
	b.retain(abs - m2tsLookback)
	end := abs + int64(n)
	for b.low+int64(len(b.data)) < end {
		if b.eof {
			if b.pos >= b.low+int64(len(b.data)) {
				return io.EOF
			}
			return io.ErrUnexpectedEOF
		}
		need := int(end - b.low)
		if cap(b.data) < need {
			grown := make([]byte, len(b.data), need)
			copy(grown, b.data)
			b.data = grown
		}
		nr, err := b.r.Read(b.data[len(b.data):cap(b.data)])
		b.data = b.data[:len(b.data)+nr]
		if err != nil {
			if err == io.EOF {
				b.eof = true
				continue
			}
			return err
		}
	}
	return nil
}

// consume marks n unconsumed bytes as consumed; they remain available as
// lookback until the window next slides.
func (b *m2tsBuffer) consume(n int) {
	b.pos += int64(n)
}

// seek moves the unconsumed position to abs, which must lie inside the
// buffered window: forward over inserted garbage, or backward, within the
// lookback, to a boundary shifted by a deleted byte.
func (b *m2tsBuffer) seek(abs int64) {
	if abs < b.low || abs > b.low+int64(len(b.data)) {
		panic("packet: M2TS seek outside buffered window")
	}
	b.pos = abs
}
