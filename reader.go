/*
This file is based on the source code available at https://github.com/pkg/json under BSD-2-Clause License

Copyright (c) 2020, Dave Cheney <dave@cheney.net>
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

package gosax

import (
	"bytes"
	"io"
)

// A byteReader implements a sliding window over an io.Reader.
type byteReader struct {
	data   []byte
	offset int
	r      io.Reader
	err    error

	// base is the stream byte offset of data[0]. It is advanced whenever
	// consumed bytes are dropped from the front of the buffer.
	base int64
	// line and col are the 0-based line and byte column of the parse
	// cursor, which sits at data[offset] and points just past the end of
	// the most recently returned event. Lines are counted on '\n' and
	// columns are counted in bytes.
	line int
	col  int
}

var newline = []byte{'\n'}

// advance moves the parse cursor forward by n bytes that make up the
// event just returned and folds their newline/column information into
// the cursor position. Every input byte passes through advance exactly
// once, so the total work is linear in the document size and the
// position queries stay O(1) regardless of how the underlying reader
// splits the input.
func (b *byteReader) advance(n int) {
	if n <= 0 {
		return
	}
	p := b.data[b.offset : b.offset+n]
	if i := bytes.LastIndexByte(p, '\n'); i >= 0 {
		b.line += bytes.Count(p, newline)
		b.col = n - i - 1
	} else {
		b.col += n
	}
	b.offset += n
}

// drop discards the first n bytes of data. It is always called with the
// current parse offset, so the discarded prefix ends at the cursor and
// the new data[0] is that same cursor position whose line/column are
// already tracked in b.line/b.col. Only the stream base needs to move.
func (b *byteReader) drop(n int) {
	b.base += int64(n)
}

// window returns the current window.
// The window is invalidated by calls to advance or extend.
func (b *byteReader) window() []byte {
	return b.data[b.offset:]
}

// tuning constants for byteReader.extend.
const (
	newBufferSize = 4096
	minReadSize   = newBufferSize >> 2
)

// extend extends the window with data from the underlying reader.
func (b *byteReader) extend() int {
	if b.err != nil {
		return 0
	}

	remaining := len(b.data) - b.offset
	if remaining == 0 {
		b.drop(b.offset)
		b.data = b.data[:0]
		b.offset = 0
	}
	if cap(b.data)-len(b.data) >= minReadSize {
		// nothing to do, enough space exists between len and cap.
	} else if cap(b.data)-remaining >= minReadSize {
		// buffer has enough space if we move the data to the front.
		b.compact()
	} else {
		// otherwise, we must allocate/extend a new buffer
		b.grow()
	}
	remaining += b.offset
	n, err := b.r.Read(b.data[remaining:cap(b.data)])
	// reduce length to the existing plus the data we read.
	b.data = b.data[:remaining+n]
	b.err = err
	return n
}

// grow grows the buffer, moving the active data to the front.
func (b *byteReader) grow() {
	b.drop(b.offset)
	buf := make([]byte, max(cap(b.data)*2, newBufferSize))
	copy(buf, b.data[b.offset:])
	b.data = buf
	b.offset = 0
}

// compact moves the active data to the front of the buffer.
func (b *byteReader) compact() {
	b.drop(b.offset)
	copy(b.data, b.data[b.offset:])
	b.offset = 0
}
