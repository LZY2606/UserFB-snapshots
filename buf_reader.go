// Copyright 2016 Albert Nigmatzianov. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package id3v2

import (
	"bufio"
	"bytes"
	"io"
)

// bufReader is used for convenient parsing of frames.
type bufReader struct {
	buf *bufio.Reader
	err error

	// bodyCap is a capacity hint for ReadAll: the wire size of the frame
	// body currently being read. It lets ReadAll allocate the result in
	// one shot instead of growing it repeatedly.
	bodyCap int64
}

// newBufReader returns *bufReader with specified rd.
func newBufReader(rd io.Reader) *bufReader {
	return &bufReader{buf: bufio.NewReader(rd)}
}

func (br *bufReader) Discard(n int) {
	if br.err != nil {
		return
	}
	_, br.err = br.buf.Discard(n)
}

func (br *bufReader) Err() error {
	return br.err
}

// Read calls br.buf.Read(p) and returns the results of it.
// It does nothing, if br.err != nil.
//
// NOTE: if br.buf.Read(p) returns the error, it doesn't save it in
// br.err and it's not returned from br.Err().
func (br *bufReader) Read(p []byte) (n int, err error) {
	if br.err != nil {
		return 0, br.err
	}
	return br.buf.Read(p)
}

// exactBodyAllocLimit is the largest frame body that ReadAll allocates in
// one shot of the declared size. Larger declared sizes start in a small
// buffer instead: a truncated file that claims a hundreds-of-MB body but
// contains only a few dozen bytes never fills that buffer and so never
// pays for the claimed size, while a genuinely large body that does fill
// it grows to the exact declared size in one step.
const exactBodyAllocLimit = 256 * 1024 // 256 KiB

// largeBodyStartSize is the starting buffer for a body larger than
// exactBodyAllocLimit. It is no bigger than the slack the memory budget
// allows a tiny file that declares a huge size.
const largeBodyStartSize = 64 * 1024 // 64 KiB

// ReadAll reads until EOF and returns the data it read.
// A successful call returns err == nil, not err == EOF.
//
// Bodies up to exactBodyAllocLimit are allocated with the exact final
// capacity in one shot, so even a large attached picture costs a single
// allocation instead of a repeatedly growing buffer. A body that declares
// a size above that limit starts small and only commits to the full size
// once real data has proven the start of the body is present, which keeps
// a malformed, truncated file from reserving the size it merely claims.
func (br *bufReader) ReadAll() []byte {
	if br.err != nil {
		return nil
	}

	initial := int(br.bodyCap)
	if initial < bytes.MinRead {
		initial = bytes.MinRead
	}
	if initial > exactBodyAllocLimit {
		initial = largeBodyStartSize
	}
	data := make([]byte, 0, initial)

	for {
		n, err := br.Read(data[len(data):cap(data)])
		data = data[:len(data)+n]
		if err == io.EOF {
			return data
		}
		if err != nil {
			if br.err == nil {
				br.err = err
			}
			return nil
		}
		if len(data) == cap(data) {
			// The whole current buffer is real data. If a larger body was
			// declared, reserve exactly that now; otherwise double.
			next := cap(data) * 2
			if br.bodyCap > int64(cap(data)) {
				next = int(br.bodyCap)
			}
			grown := make([]byte, len(data), next)
			copy(grown, data)
			data = grown
		}
	}
}

func (br *bufReader) ReadByte() byte {
	if br.err != nil {
		return 0
	}
	var b byte
	b, br.err = br.buf.ReadByte()
	return b
}

// Next returns a slice containing the next n bytes from the buffer,
// advancing the buffer as if the bytes had been returned by Read.
// If there are fewer than n bytes in the buffer, Next returns the entire buffer.
// The slice is only valid until the next call to a read or write method.
func (br *bufReader) Next(n int) []byte {
	if br.err != nil {
		return nil
	}
	var b []byte
	b, br.err = br.next(n)
	return b
}

func (br *bufReader) next(n int) ([]byte, error) {
	if n == 0 {
		return nil, nil
	}

	peeked, err := br.buf.Peek(n)
	if err != nil {
		return nil, err
	}

	if _, err := br.buf.Discard(n); err != nil {
		return nil, err
	}

	return peeked, nil
}

// readTillDelim reads until the first occurrence of delim in the input,
// returning a slice containing the data up to and NOT including the delim.
// If ReadTillDelim encounters an error before finding a delimiter,
// it returns the data read before the error and the error itself.
// ReadTillDelim returns err != nil if and only if ReadTillDelim didn't find
// delim.
func (br *bufReader) readTillDelim(delim byte) ([]byte, error) {
	read, err := br.buf.ReadBytes(delim)
	if err != nil || len(read) == 0 {
		return read, err
	}
	err = br.buf.UnreadByte()
	return read[:len(read)-1], err
}

// readTillDelims reads until the first occurrence of delims in the input,
// returning a slice containing the data up to and NOT including the delimiters.
// If ReadTillDelims encounters an error before finding a delimiters,
// it returns the data read before the error and the error itself.
// ReadTillDelims returns err != nil if and only if ReadTillDelims didn't find
// delims.
func (br *bufReader) readTillDelims(delims []byte) ([]byte, error) {
	if len(delims) == 0 {
		return nil, nil
	}
	if len(delims) == 1 {
		return br.readTillDelim(delims[0])
	}

	result := make([]byte, 0)

	for {
		read, err := br.readTillDelim(delims[0])
		if err != nil {
			return result, err
		}
		result = append(result, read...)

		peeked, err := br.buf.Peek(len(delims))
		if err != nil {
			return result, err
		}

		if bytes.Equal(peeked, delims) {
			break
		}

		b, err := br.buf.ReadByte()
		if err != nil {
			return result, err
		}
		result = append(result, b)
	}

	return result, nil
}

// ReadText reads until the first occurrence of delims in the input,
// returning a slice containing the data up to and NOT including the delimiters.
// But it discards then termination bytes according to provided encoding.
func (br *bufReader) ReadText(encoding Encoding) []byte {
	if br.err != nil {
		return nil
	}

	var text []byte
	delims := encoding.TerminationBytes
	text, br.err = br.readTillDelims(delims)

	// See https://github.com/bogem/id3v2/issues/51.
	if encoding.Equals(EncodingUTF16) &&
		// See https://github.com/bogem/id3v2/issues/53#issuecomment-604038434.
		!bytes.Equal(text, bom) {
		text = append(text, br.ReadByte())
	}

	br.Discard(len(delims))

	return text
}

func (br *bufReader) Reset(rd io.Reader) {
	br.buf.Reset(rd)
	br.err = nil
	br.bodyCap = 0
}

// ResetBody prepares br to parse one frame body of bodySize wire bytes
// served by rd (a *limitedReader that already enforces the boundary and,
// if needed, de-unsynchronisation).
func (br *bufReader) ResetBody(rd io.Reader, bodySize int64) {
	br.buf.Reset(rd)
	br.err = nil
	br.bodyCap = bodySize
}
