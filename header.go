// Copyright 2016 Albert Nigmatzianov. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package id3v2

import (
	"bytes"
	"errors"
	"io"
)

const tagHeaderSize = 10

var (
	id3Identifier = []byte("ID3")
	errNoTag      = errors.New("there is no tag in file")
)

var ErrSmallHeaderSize = errors.New("size of tag header is less than expected")

type tagHeader struct {
	// FramesSize is the size of the frames area as declared in the tag
	// header size field.
	FramesSize int64
	Version    byte

	// Unsync reports that the whole tag uses tag-level unsynchronisation
	// (ID3v2.3, tag header flag 0x80).
	Unsync bool

	// ExtendedHeader reports that an extended header follows the tag
	// header. ExtendedSize is its whole size on the wire, including the
	// bytes of its size field.
	ExtendedHeader bool
	ExtendedSize   int64
}

// parseHeader parses tag header in rd.
// If there is no tag in rd, it returns errNoTag.
// If rd is smaller than expected, it returns ErrSmallHeaderSize.
//
// It uses io.ReadFull, so readers that deliver only a few bytes per call
// (e.g. network connections) are handled correctly.
func parseHeader(rd io.Reader) (tagHeader, error) {
	var header tagHeader

	data := make([]byte, tagHeaderSize)
	if _, err := io.ReadFull(rd, data); err != nil {
		if err == io.ErrUnexpectedEOF {
			// Some data arrived but not the whole 10-byte header.
			return header, ErrSmallHeaderSize
		}
		// io.EOF means no bytes were read at all (no tag), any other
		// error comes straight from the reader.
		return header, err
	}

	if !isID3Tag(data[0:3]) {
		return header, errNoTag
	}

	header.Version = data[3]
	header.Unsync = data[5]&0x80 != 0
	header.ExtendedHeader = data[5]&0x40 != 0

	// Tag header size is always synchsafe.
	size, err := parseSize(data[6:], true)
	if err != nil {
		return header, err
	}

	header.FramesSize = size
	return header, nil
}

// parseExtendedHeader reads the extended header from br and returns the
// number of wire bytes it occupies in the frames area (its size field
// included). It is called only when the tag header flags announce an
// extended header. framesSize bounds every read, so a bogus size can never
// make the parser buffer more data than the tag actually declares.
//
// Real-world tags disagree about whether the size field counts itself:
// ID3v2.3/2.4 specs exclude it (total wire size is size+4), but some
// writers include it. The ambiguity is resolved by peeking at the bytes
// right after the header and accepting the interpretation that is followed
// by a valid frame identifier.
func parseExtendedHeader(br *bufReader, version byte, framesSize int64) (int64, error) {
	sizeBuf := make([]byte, 4)
	if _, err := io.ReadFull(br, sizeBuf); err != nil {
		return 0, err
	}

	var size int64
	if version == 4 {
		// In ID3v2.4 the size field is synchsafe.
		s, err := parseSize(sizeBuf, true)
		if err != nil {
			return 0, err
		}
		size = s
	} else {
		// In ID3v2.3 the size is a plain 32-bit integer.
		for _, b := range sizeBuf {
			size = (size << 8) | int64(b)
		}
	}
	if size <= 0 {
		return 0, ErrInvalidSizeFormat
	}

	// Total wire size assuming the size field does not count itself.
	specTotal := size + 4
	specFits := specTotal <= framesSize
	selfFits := size >= 4 && size <= framesSize

	var total int64
	switch {
	case specFits:
		total = specTotal
	case selfFits:
		// Spec interpretation does not fit, but a self-inclusive size does.
		total = size
	default:
		return 0, ErrBodyOverflow
	}

	// With the spec-compliant total, check whether the bytes actually look
	// like a self-inclusive size instead: only size-4 header bytes would
	// remain before the first frame. Prefer that interpretation when a
	// valid frame identifier shows up exactly there. Peek is bounded, so an
	// implausibly large declared size can never cause a big allocation.
	const maxPeek = 4096
	if specFits && selfFits && size <= maxPeek {
		if peeked, err := br.buf.Peek(int(size)); err == nil && looksLikeFrameID(peeked[size-4:]) {
			total = size
		}
	}

	// Discard everything of the extended header past its size field.
	rest := total - 4
	br.Discard(int(rest))
	if err := br.Err(); err != nil {
		return 0, err
	}
	return total, nil
}

// looksLikeFrameID reports whether b starts with a valid ID3v2 frame
// identifier (four uppercase ASCII letters/digits). Padding starts with
// zero bytes and is therefore rejected.
func looksLikeFrameID(b []byte) bool {
	if len(b) < 4 {
		return false
	}
	for _, c := range b[:4] {
		if !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
			return false
		}
	}
	return true
}

func isID3Tag(data []byte) bool {
	return len(data) == len(id3Identifier) && bytes.Equal(data, id3Identifier)
}
