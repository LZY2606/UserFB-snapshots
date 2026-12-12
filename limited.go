// Copyright 2016 Albert Nigmatzianov. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package id3v2

import "io"

// limitedReader reads at most N bytes from R and reverses ID3v2
// unsynchronisation on the fly when unsync is true.
//
// N is always the number of *wire* bytes a frame occupies in the tag:
// the frame size in a frame header counts the unsynchronised
// representation, so a frame is fully consumed exactly when N reaches 0,
// which keeps frame boundaries aligned even if the last logical byte is
// an escaped 0xFF (0xFF 0x00 on disk).
//
// It is a safer alternative to io.LimitedReader: N is checked against the
// remaining tag area before use, so a malformed size can never make the
// parser allocate or copy more data than the tag actually contains.
type limitedReader struct {
	R      io.Reader
	N      int64
	unsync bool

	// pendingFF is true when the previous input byte was a 0xFF that still
	// waits for the next byte to decide whether it starts an escape pair.
	pendingFF bool
}

// Read implements io.Reader. It returns io.EOF once all N wire bytes were
// consumed. If R ends before that, io.ErrUnexpectedEOF is returned.
func (l *limitedReader) Read(p []byte) (int, error) {
	if l.N <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > l.N {
		p = p[:l.N]
	}

	if !l.unsync {
		n, err := l.R.Read(p)
		l.N -= int64(n)
		if err == io.EOF && l.N > 0 {
			// R ended while declared frame bytes are still missing.
			err = io.ErrUnexpectedEOF
		}
		return n, err
	}

	// At most len(p) wire bytes are needed, because de-unsynchronisation
	// only ever shrinks the data.
	n, rerr := l.R.Read(p)
	if n == 0 {
		if rerr == io.EOF && l.N > 0 {
			return 0, io.ErrUnexpectedEOF
		}
		return 0, rerr
	}
	l.N -= int64(n)

	out := 0
	for i := 0; i < n; i++ {
		b := p[i]
		if l.pendingFF {
			l.pendingFF = false
			if b == 0x00 {
				// Escaped 0xFF: drop the inserted zero, the 0xFF was
				// already emitted on the previous iteration.
				continue
			}
		}
		p[out] = b
		out++
		if b == 0xFF {
			l.pendingFF = true
		}
	}

	if out > 0 && rerr == io.EOF && l.N > 0 {
		rerr = io.ErrUnexpectedEOF
	}
	return out, rerr
}

// tagUnsynchronisedReader reverses the tag-level unsynchronisation scheme
// (ID3v2.3, tag header flag 0x80) over the whole frames area. Unlike the
// frame-level variant it has no byte limit of its own.
type tagUnsynchronisedReader struct {
	r         io.Reader
	pendingFF bool
}

func (t *tagUnsynchronisedReader) Read(p []byte) (int, error) {
	n, err := t.r.Read(p)
	if n == 0 {
		return 0, err
	}

	out := 0
	for i := 0; i < n; i++ {
		b := p[i]
		if t.pendingFF {
			t.pendingFF = false
			if b == 0x00 {
				continue
			}
		}
		p[out] = b
		out++
		if b == 0xFF {
			t.pendingFF = true
		}
	}
	return out, err
}
