// Copyright 2014-2022 Ulrich Kunitz. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package lzma

import (
	"errors"
)

// dictSegSize is the allocation unit of the decoder dictionary.
const dictSegSize = 1 << 16

// decoderDict provides the dictionary for the decoder. The dictionary
// stores the decompressed data in a list of segments that are allocated
// lazily while data is decompressed. A large dictionary capacity
// therefore doesn't imply a large memory allocation. Segments are
// dropped once they are neither required as dictionary history nor as
// read buffer.
type decoderDict struct {
	// segments of the dictionary, oldest first
	segs [][]byte
	// absolute position of the first byte of segs[0]
	base int64
	// absolute position of the last dictionary reset
	resetBase int64
	// absolute write position (head of the dictionary)
	head int64
	// absolute read position
	read int64
	// dictionary capacity
	capacity int64
}

// newDecoderDict creates a new decoder dictionary. The dictionary
// buffer grows lazily up to the given capacity while data is
// decompressed.
func newDecoderDict(dictCap int) (d *decoderDict, err error) {
	// lower limit supports easy test cases
	if !(1 <= dictCap && int64(dictCap) <= MaxDictCap) {
		return nil, errors.New("lzma: dictCap out of range")
	}
	d = &decoderDict{capacity: int64(dictCap)}
	return d, nil
}

// Reset clears the dictionary. The read buffer is not changed, so the
// buffered data can still be read.
func (d *decoderDict) Reset() {
	d.resetBase = d.head
}

// WriteByte writes a single byte into the dictionary. It is used to
// write literals into the dictionary.
func (d *decoderDict) WriteByte(c byte) error {
	if d.Available() < 1 {
		return ErrNoSpace
	}
	d.appendByte(c)
	return nil
}

// pos returns the position of the dictionary head relative to the last
// reset of the dictionary.
func (d *decoderDict) pos() int64 { return d.head - d.resetBase }

// dictLen returns the actual length of the dictionary.
func (d *decoderDict) dictLen() int {
	if pos := d.pos(); pos < d.capacity {
		return int(pos)
	}
	return int(d.capacity)
}

// byteAt returns a byte stored in the dictionary. If the distance is
// non-positive or exceeds the current length of the dictionary the zero
// byte is returned.
func (d *decoderDict) byteAt(dist int) byte {
	if !(0 < dist && dist <= d.dictLen()) {
		return 0
	}
	i := int(d.head - int64(dist) - d.base)
	return d.segs[i/dictSegSize][i%dictSegSize]
}

// appendByte appends a single byte to the dictionary. The caller must
// ensure that space is available.
func (d *decoderDict) appendByte(c byte) {
	i := int(d.head - d.base)
	if i == len(d.segs)*dictSegSize {
		d.segs = append(d.segs, make([]byte, dictSegSize))
	}
	d.segs[i/dictSegSize][i%dictSegSize] = c
	d.head++
}

// appendBytes appends a slice of bytes to the dictionary. The caller
// must ensure that sufficient space is available.
func (d *decoderDict) appendBytes(p []byte) {
	for len(p) > 0 {
		i := int(d.head - d.base)
		if i == len(d.segs)*dictSegSize {
			d.segs = append(d.segs, make([]byte, dictSegSize))
		}
		k := copy(d.segs[i/dictSegSize][i%dictSegSize:], p)
		d.head += int64(k)
		p = p[k:]
	}
}

// writeMatch writes the match at the top of the dictionary. The given
// distance must point in the current dictionary and the length must not
// exceed the maximum length 273 supported in LZMA.
//
// The error value ErrNoSpace indicates that no space is available in
// the dictionary for writing. You need to read from the dictionary
// first.
func (d *decoderDict) writeMatch(dist int64, length int) error {
	if !(0 < dist && dist <= int64(d.dictLen())) {
		return errors.New("writeMatch: distance out of range")
	}
	if !(0 < length && length <= maxMatchLen) {
		return errors.New("writeMatch: length out of range")
	}
	if length > d.Available() {
		return ErrNoSpace
	}
	for ; length > 0; length-- {
		// The byte is looked up for every single step because
		// the match may overlap itself.
		d.appendByte(d.byteAt(int(dist)))
	}
	return nil
}

// Write writes the given bytes into the dictionary and advances the
// head.
func (d *decoderDict) Write(p []byte) (n int, err error) {
	for len(p) > 0 {
		a := d.Available()
		if a == 0 {
			return n, ErrNoSpace
		}
		if a > len(p) {
			a = len(p)
		}
		d.appendBytes(p[:a])
		p = p[a:]
		n += a
	}
	return n, nil
}

// Available returns the number of available bytes for writing into the
// decoder dictionary.
func (d *decoderDict) Available() int {
	a := d.capacity - (d.head - d.read)
	if a < 0 {
		return 0
	}
	return int(a)
}

// dropSegments removes segments that are neither required as dictionary
// history nor as read buffer.
func (d *decoderDict) dropSegments() {
	floor := d.read
	if h := d.head - d.capacity; h < floor {
		floor = h
	}
	for len(d.segs) > 0 && d.base+dictSegSize <= floor {
		d.segs[0] = nil
		d.segs = d.segs[1:]
		d.base += dictSegSize
	}
}

// Read reads data from the decoder dictionary.
func (d *decoderDict) Read(p []byte) (n int, err error) {
	for n < len(p) && d.read < d.head {
		i := int(d.read - d.base)
		src := d.segs[i/dictSegSize][i%dictSegSize:]
		if k := int(d.head - d.read); k < len(src) {
			src = src[:k]
		}
		k := copy(p[n:], src)
		d.read += int64(k)
		n += k
	}
	d.dropSegments()
	return n, nil
}
