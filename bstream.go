package tsz

import (
	"bytes"
	"encoding/binary"
	"io"
)

// bstream is a stream of bits
type bstream struct {
	// the data stream
	stream []byte

	// how many bits are valid in current byte
	//
	// For the writer this is the number of unused bits in the last byte.
	// For the reader it is the number of unread bits in stream[pos].
	count uint8

	// pos is the reader's current byte offset into stream.  Readers never
	// modify stream; the unread bits of the current byte are its low
	// `count` bits.
	pos int
}

func newBReader(b []byte) *bstream {
	// No copy: the reader is strictly read-only, so the caller's buffer is
	// never modified and decoding allocates O(1) regardless of block size.
	return &bstream{stream: b, count: 8}
}

func newBWriter(size int) *bstream {
	return &bstream{stream: make([]byte, 0, size), count: 0}
}

func (b *bstream) clone() *bstream {
	d := make([]byte, len(b.stream))
	copy(d, b.stream)
	return &bstream{stream: d, count: b.count}
}

func (b *bstream) bytes() []byte {
	return b.stream
}

type bit bool

const (
	zero bit = false
	one  bit = true
)

func (b *bstream) writeBit(bit bit) {

	if b.count == 0 {
		b.stream = append(b.stream, 0)
		b.count = 8
	}

	i := len(b.stream) - 1

	if bit {
		b.stream[i] |= 1 << (b.count - 1)
	}

	b.count--
}

func (b *bstream) writeByte(byt byte) {

	if b.count == 0 {
		b.stream = append(b.stream, 0)
		b.count = 8
	}

	i := len(b.stream) - 1

	// fill up b.b with b.count bits from byt
	b.stream[i] |= byt >> (8 - b.count)

	b.stream = append(b.stream, 0)
	i++
	b.stream[i] = byt << b.count
}

func (b *bstream) writeBits(u uint64, nbits int) {
	u <<= (64 - uint(nbits))
	for nbits >= 8 {
		byt := byte(u >> 56)
		b.writeByte(byt)
		u <<= 8
		nbits -= 8
	}

	for nbits > 0 {
		b.writeBit((u >> 63) == 1)
		u <<= 1
		nbits--
	}
}

func (b *bstream) readBit() (bit, error) {

	if b.pos >= len(b.stream) {
		return false, io.EOF
	}

	if b.count == 0 {
		b.pos++
		b.count = 8
		if b.pos >= len(b.stream) {
			return false, io.EOF
		}
	}

	b.count--
	return b.stream[b.pos]>>b.count&1 != 0, nil
}

// readByte reads 8 bits, advancing to the next byte if needed.  A partially
// consumed current byte keeps its remaining count: the returned byte is the
// unread bits followed by the high bits of the next byte.
func (b *bstream) readByte() (byte, error) {

	if b.pos >= len(b.stream) {
		return 0, io.EOF
	}

	if b.count == 0 {
		b.pos++
		b.count = 8
		if b.pos >= len(b.stream) {
			return 0, io.EOF
		}
	}

	if b.count == 8 {
		b.count = 0
		return b.stream[b.pos], nil
	}

	if b.pos+1 >= len(b.stream) {
		b.pos++
		return 0, io.EOF
	}

	byt := b.stream[b.pos] << (8 - b.count)
	byt |= b.stream[b.pos+1] >> b.count
	b.pos++

	return byt, nil
}

func (b *bstream) readBits(nbits int) (uint64, error) {

	var u uint64

	for nbits >= 8 {
		byt, err := b.readByte()
		if err != nil {
			return 0, err
		}

		u = (u << 8) | uint64(byt)
		nbits -= 8
	}

	if nbits == 0 {
		return u, nil
	}

	if b.pos >= len(b.stream) {
		return 0, io.EOF
	}

	if b.count == 0 {
		b.pos++
		b.count = 8
		if b.pos >= len(b.stream) {
			return 0, io.EOF
		}
	}

	if nbits > int(b.count) {
		// take all the bits left in the current byte
		u = (u << uint(b.count)) | uint64(b.stream[b.pos]&byte(uint64(1)<<b.count-1))
		nbits -= int(b.count)
		b.pos++
		if b.pos >= len(b.stream) {
			return 0, io.EOF
		}
		b.count = 8
	}

	// nbits is now in [1, b.count]
	shift := b.count - uint8(nbits)
	mask := byte(uint64(1)<<uint(nbits) - 1)
	u = (u << uint(nbits)) | uint64(b.stream[b.pos]>>shift&mask)
	b.count -= uint8(nbits)
	return u, nil
}

// bitsRemaining returns how many unread bits are left.
func (b *bstream) bitsRemaining() int {
	if b.pos >= len(b.stream) {
		return 0
	}
	return (len(b.stream)-b.pos-1)*8 + int(b.count)
}

// peekOnesThenZero reports whether the unread bits are n one-bits followed by
// zeros for the rest of the input.  It does not advance the reader.
func (b *bstream) peekOnesThenZero(n int) bool {
	tmp := *b
	for i := 0; i < n; i++ {
		bit, err := tmp.readBit()
		if err != nil || bit != one {
			return false
		}
	}
	return tmp.restIsZero()
}

// restIsZero reports whether every unread bit, including any whole bytes
// after the current one, is zero.  It does not advance the reader.
func (b *bstream) restIsZero() bool {
	if b.pos >= len(b.stream) {
		return true
	}
	if b.count != 0 && b.stream[b.pos]&byte(uint64(1)<<b.count-1) != 0 {
		return false
	}
	for _, byt := range b.stream[b.pos+1:] {
		if byt != 0 {
			return false
		}
	}
	return true
}

// MarshalBinary implements the encoding.BinaryMarshaler interface
func (b *bstream) MarshalBinary() ([]byte, error) {
	buf := new(bytes.Buffer)
	err := binary.Write(buf, binary.BigEndian, b.count)
	if err != nil {
		return nil, err
	}
	err = binary.Write(buf, binary.BigEndian, b.stream)
	if err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

// UnmarshalBinary implements the encoding.BinaryUnmarshaler interface
func (b *bstream) UnmarshalBinary(bIn []byte) error {
	buf := bytes.NewReader(bIn)
	err := binary.Read(buf, binary.BigEndian, &b.count)
	if err != nil {
		return err
	}
	b.stream = make([]byte, buf.Len())
	return binary.Read(buf, binary.BigEndian, &b.stream)
}
