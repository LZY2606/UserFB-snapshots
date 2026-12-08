//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package flv

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"

	"github.com/yutopp/go-flv/tag"
)

type Decoder struct {
	r           io.Reader
	header      *Header
	decodedOnce bool

	// cr counts the bytes consumed from the underlying stream.
	cr *countingReader

	// expectedOffset is the position in the stream where the next
	// PreviousTagSize field is expected to start. It is used to detect
	// streams which end in the middle of a tag payload.
	expectedOffset int64

	// expectedPrevTagSize is the size (tag header + payload) of the
	// previously decoded tag. The PreviousTagSize field preceding the
	// next tag must match this value.
	expectedPrevTagSize uint32

	// cleanEOF is set once the stream has ended at a tag boundary.
	cleanEOF bool

	// brokenErr latches the first structural error of the stream. Once
	// set, Decode never yields further tags.
	brokenErr error
}

func NewDecoder(r io.Reader) (*Decoder, error) {
	cr := &countingReader{r: r}

	header, err := DecodeFlvHeader(cr)
	if err != nil {
		return nil, err
	}

	if header.DataOffset > HeaderLength {
		offset := header.DataOffset - HeaderLength
		if _, err := io.CopyN(io.Discard, cr, int64(offset)); err != nil {
			return nil, err
		}
	}

	return &Decoder{
		r:              cr,
		cr:             cr,
		header:         header,
		expectedOffset: cr.n,
	}, nil
}

func (dec *Decoder) Header() *Header {
	return dec.header
}

func (dec *Decoder) Decode(flvTag *tag.FlvTag) error {
	if dec.brokenErr != nil {
		return dec.brokenErr
	}
	if dec.cleanEOF {
		return io.EOF
	}

	// read previous tag size
	previousTagSize, err := dec.decodeTagSize()
	if err != nil {
		if err == io.EOF {
			if dec.cr.n != dec.expectedOffset {
				// The stream ended in the middle of the previous
				// tag (e.g. a truncated payload): this is not a
				// clean termination.
				return dec.breakWith(fmt.Errorf("stream is truncated in the middle of a tag: %w", io.ErrUnexpectedEOF))
			}
			// The stream ended at a tag boundary.
			dec.cleanEOF = true
			return io.EOF
		}
		return dec.breakWith(fmt.Errorf("failed to decode tag size: %w", err))
	}
	// first size must be 0
	if !dec.decodedOnce {
		if previousTagSize != 0 {
			return dec.breakWith(fmt.Errorf("initial tag size should be 0: Actual = %d", previousTagSize))
		}

		dec.decodedOnce = true
	} else if previousTagSize != dec.expectedPrevTagSize {
		return dec.breakWith(fmt.Errorf(
			"previous tag size is mismatched: Expected = %d, Actual = %d",
			dec.expectedPrevTagSize,
			previousTagSize,
		))
	}

	// decode tag
	dataSize, err := tag.DecodeFlvTagWithDataSize(dec.r, flvTag)
	if err != nil {
		if err == io.EOF {
			// The stream ended right after a previous tag size field,
			// which is a standard way to terminate FLV streams.
			dec.cleanEOF = true
			return io.EOF
		}
		// The payload of a broken tag has already been discarded, thus
		// the stream is still positioned at the next tag and decoding
		// can continue.
		dec.expectedOffset = dec.cr.n
		dec.expectedPrevTagSize = 11 + dataSize
		return err
	}

	dec.expectedOffset = dec.cr.n + int64(dataSize)
	dec.expectedPrevTagSize = 11 + dataSize
	return nil
}

// breakWith latches a structural error: the stream can no longer be
// parsed reliably, so all subsequent Decode calls return the same error
// instead of yielding possibly misaligned tags.
func (dec *Decoder) breakWith(err error) error {
	dec.brokenErr = err
	return err
}

func (dec *Decoder) decodeTagSize() (uint32, error) {
	buf := make([]byte, 4)
	if _, err := io.ReadAtLeast(dec.r, buf, len(buf)); err != nil {
		return 0, err
	}

	return binary.BigEndian.Uint32(buf), nil
}

// countingReader wraps a reader and counts the bytes consumed from it.
type countingReader struct {
	r io.Reader
	n int64
}

func (c *countingReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.n += int64(n)
	return n, err
}

func DecodeFlvHeader(r io.Reader) (*Header, error) {
	buf := make([]byte, HeaderLength)
	if _, err := io.ReadAtLeast(r, buf, len(buf)); err != nil {
		return nil, err
	}

	signature := buf[0:3]
	if !bytes.Equal(signature, HeaderSignature) {
		return nil, fmt.Errorf("signature is not matched (FLV): %+v", signature)
	}

	version := buf[3]

	flags := buf[4]
	flagsAudio := (flags & 0b00000100) >> 2
	flagsVideo := (flags & 0b00000001)

	dataOffset := binary.BigEndian.Uint32(buf[5:9])

	header := &Header{
		Version:    version,
		DataOffset: dataOffset,
	}

	if flagsAudio != 0 {
		header.Flags |= FlagsAudio
	}
	if flagsVideo != 0 {
		header.Flags |= FlagsVideo
	}

	return header, nil
}
