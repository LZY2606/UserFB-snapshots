// Copyright 2017 Hajime Hoshi
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package bits

type Bits struct {
	vec     []byte
	bitPos  int
	bytePos int
}

func New(vec []byte) *Bits {
	return &Bits{
		vec: vec,
	}
}

func Append(bits *Bits, buf []byte) *Bits {
	return New(append(bits.vec, buf...))
}

// Reset re-initializes b to read vec from its beginning.
func (b *Bits) Reset(vec []byte) {
	b.vec = vec
	b.bitPos = 0
	b.bytePos = 0
}

// NewSized returns an empty Bits whose buffer can grow to size bytes without
// reallocating.
func NewSized(size int) *Bits {
	return &Bits{
		vec: make([]byte, 0, size),
	}
}

// Reserve ensures the underlying buffer has room for at least size bytes
// without changing its length or read position.
func (b *Bits) Reserve(size int) {
	if cap(b.vec) < size {
		vec := make([]byte, len(b.vec), size)
		copy(vec, b.vec)
		b.vec = vec
	}
}

// Resize resizes the underlying buffer to size bytes, reusing the existing
// storage when it is large enough, and resets the read position to the
// beginning. Existing bytes are preserved.
func (b *Bits) Resize(size int) []byte {
	if cap(b.vec) < size {
		vec := make([]byte, size)
		copy(vec, b.vec)
		b.vec = vec
	} else {
		b.vec = b.vec[:size]
	}
	b.bitPos = 0
	b.bytePos = 0
	return b.vec
}

func (b *Bits) Bit() int {
	if len(b.vec) <= b.bytePos {
		// TODO: Should this return error?
		return 0
	}
	tmp := uint(b.vec[b.bytePos]) >> (7 - uint(b.bitPos))
	tmp &= 0x01
	b.bytePos += (b.bitPos + 1) >> 3
	b.bitPos = (b.bitPos + 1) & 0x07
	return int(tmp)
}

func (b *Bits) Bits(num int) int {
	if num == 0 {
		return 0
	}
	if len(b.vec) <= b.bytePos {
		// TODO: Should this return error?
		return 0
	}
	// Assemble up to four bytes into a big-endian word. Bytes past the end of
	// the buffer read as zero, matching the old copy-into-a-zeroed-array
	// behavior without allocating.
	var tmp uint32
	rem := len(b.vec) - b.bytePos
	if rem >= 4 {
		tmp = uint32(b.vec[b.bytePos])<<24 | uint32(b.vec[b.bytePos+1])<<16 |
			uint32(b.vec[b.bytePos+2])<<8 | uint32(b.vec[b.bytePos+3])
	} else {
		for i := 0; i < rem; i++ {
			tmp |= uint32(b.vec[b.bytePos+i]) << (24 - 8*uint(i))
		}
	}
	tmp <<= uint(b.bitPos)
	tmp >>= (32 - uint(num))
	b.bytePos += (b.bitPos + num) >> 3
	b.bitPos = (b.bitPos + num) & 0x07
	return int(tmp)
}

func (b *Bits) BitPos() int {
	return b.bytePos<<3 + b.bitPos
}

func (b *Bits) SetPos(pos int) {
	b.bytePos = pos >> 3
	b.bitPos = pos & 0x7
}

func (b *Bits) LenInBytes() int {
	return len(b.vec)
}

// Bytes returns the whole underlying buffer.
func (b *Bits) Bytes() []byte {
	return b.vec
}

func (b *Bits) Tail(offset int) []byte {
	if offset <= 0 {
		return b.vec[len(b.vec):]
	}
	if offset > len(b.vec) {
		return b.vec
	}
	return b.vec[len(b.vec)-offset:]
}
