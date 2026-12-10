//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import "io"

// ChunkStreamerReader is a buffered byte reader with strict read semantics:
// readFull always fills the whole destination slice. It keeps any bytes a
// single underlying Read returned beyond what was asked for, so parsing is
// correct regardless of how the network splits the stream (1 byte at a time,
// whole segments, or anything in between).
type ChunkStreamerReader struct {
	reader io.Reader

	buf []byte
	off int
	end int

	totalReadBytes    uint32 // TODO: Check overflow
	fragmentReadBytes uint32
}

const chunkStreamerReaderBufferSize = 4096

func (r *ChunkStreamerReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}

	if r.off >= r.end {
		// Large reads bypass the internal buffer.
		if len(p) >= len(r.buf) {
			n, err := r.reader.Read(p)
			r.totalReadBytes += uint32(n)
			r.fragmentReadBytes += uint32(n)
			return n, err
		}

		n, err := r.reader.Read(r.buf)
		if n == 0 {
			return 0, err
		}
		r.off = 0
		r.end = n
		r.totalReadBytes += uint32(n)
		r.fragmentReadBytes += uint32(n)
	}

	n := copy(p, r.buf[r.off:r.end])
	r.off += n
	return n, nil
}

// readByte reads exactly one byte.
func (r *ChunkStreamerReader) readByte() (byte, error) {
	if r.off < r.end {
		b := r.buf[r.off]
		r.off++
		return b, nil
	}
	var b [1]byte
	if err := r.readFull(b[:]); err != nil {
		return 0, err
	}
	return b[0], nil
}

// readFull fills p completely. It only ever copies out of the internal
// buffer; the caller's slice is never passed across the io.Reader interface,
// which would otherwise force it (and the fixed-size header arrays of the
// callers) onto the heap. An unexpected EOF is reported as
// io.ErrUnexpectedEOF instead of losing the parse position.
func (r *ChunkStreamerReader) readFull(p []byte) error {
	want := len(p)
	got := 0
	for got < want {
		if r.off >= r.end {
			n, err := r.reader.Read(r.buf)
			if n == 0 {
				if err == nil {
					return io.ErrNoProgress
				}
				if err == io.EOF && got > 0 {
					return io.ErrUnexpectedEOF
				}
				return err
			}
			r.off = 0
			r.end = n
			r.totalReadBytes += uint32(n)
			r.fragmentReadBytes += uint32(n)
		}

		n := copy(p[got:], r.buf[r.off:r.end])
		r.off += n
		got += n
	}
	return nil
}

func (r *ChunkStreamerReader) TotalReadBytes() uint32 {
	return r.totalReadBytes
}

func (r *ChunkStreamerReader) FragmentReadBytes() uint32 {
	return r.fragmentReadBytes
}

func (r *ChunkStreamerReader) ResetFragmentReadBytes() {
	r.fragmentReadBytes = 0
}
