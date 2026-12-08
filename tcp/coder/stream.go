package coder

import (
	"errors"
	"fmt"

	"github.com/plgd-dev/go-coap/v3/message"
	"github.com/plgd-dev/go-coap/v3/message/codes"
)

// Frame is one complete CoAP over TCP message (RFC 8323 section 3.2) as
// reassembled by a FrameReader.
type Frame struct {
	Header MessageHeader
	// Body holds the options and the payload of the message.
	Body []byte
}

// FrameReader reassembles CoAP over TCP frames from a byte stream that is
// delivered in arbitrary pieces. The frame header is decoded once, as its
// bytes arrive, instead of re-parsing the buffered data after every read.
type FrameReader struct {
	maxMessageSize uint32

	// header state
	state   int
	first   byte
	extSize int
	extGot  int
	ext     uint32
	tkl     int
	tok     [message.MaxTokenSize]byte
	tokGot  int
	header  MessageHeader
	hdrSize int

	// body state
	body     []byte
	bodyNeed int
}

const (
	frameStateFirst = iota
	frameStateExtLen
	frameStateCode
	frameStateToken
	frameStateBody
)

// NewFrameReader creates a reader that rejects frames larger than maxMessageSize.
func NewFrameReader(maxMessageSize uint32) *FrameReader {
	return &FrameReader{maxMessageSize: maxMessageSize}
}

func extendedLengthSize(lenNib uint8) int {
	switch lenNib {
	case 13:
		return 1
	case 14:
		return 2
	case 15:
		return 4
	}
	return 0
}

func extendedLengthBase(lenNib uint8) uint64 {
	switch lenNib {
	case 13:
		return MessageLength13Base
	case 14:
		return MessageLength14Base
	case 15:
		return MessageLength15Base
	}
	return 0
}

// Reset drops any partially received frame.
func (r *FrameReader) Reset() {
	r.state = frameStateFirst
	r.body = nil
	r.bodyNeed = 0
}

// Feed consumes bytes of p and returns how many of them were used. When the
// consumed bytes complete a frame, the frame is returned; the caller must be
// done with it before calling Feed again.
func (r *FrameReader) Feed(p []byte) (int, *Frame, error) {
	used := 0
	if r.state == frameStateFirst && len(p) > 0 {
		// Fast path: the whole header is available in p.
		var h MessageHeader
		n, err := DefaultCoder.DecodeHeader(p, &h)
		switch {
		case err == nil:
			if err := r.startBody(h, n); err != nil {
				return n, nil, err
			}
			used = n
			p = p[n:]
		case errors.Is(err, message.ErrShortRead):
		default:
			return 0, nil, err
		}
	}
	for r.state != frameStateBody {
		if len(p) == 0 {
			return used, nil, nil
		}
		b := p[0]
		p = p[1:]
		used++
		if err := r.headerByte(b); err != nil {
			return used, nil, err
		}
	}
	n := r.bodyNeed - len(r.body)
	if n > len(p) {
		n = len(p)
	}
	r.body = append(r.body, p[:n]...)
	used += n
	if len(r.body) < r.bodyNeed {
		return used, nil, nil
	}
	f := &Frame{Header: r.header, Body: r.body}
	r.Reset()
	return used, f, nil
}

func (r *FrameReader) headerByte(b byte) error {
	switch r.state {
	case frameStateFirst:
		r.first = b
		r.tkl = int(b & 0x0f)
		if r.tkl > message.MaxTokenSize {
			return message.ErrInvalidTokenLen
		}
		r.extSize = extendedLengthSize(b >> 4)
		r.extGot = 0
		r.ext = 0
		r.tokGot = 0
		r.hdrSize = 1 + r.extSize + 1 + r.tkl
		if r.extSize > 0 {
			r.state = frameStateExtLen
		} else {
			r.state = frameStateCode
		}
	case frameStateExtLen:
		r.ext |= uint32(b) << (8 * r.extGot)
		r.extGot++
		if r.extGot == r.extSize {
			r.state = frameStateCode
		}
	case frameStateCode:
		lenNib := r.first >> 4
		opLen := uint64(lenNib)
		if r.extSize > 0 {
			opLen = extendedLengthBase(lenNib) + uint64(r.ext)
		}
		total := uint64(r.hdrSize) + opLen
		if total > messageMaxLen {
			return ErrMessageTooLong
		}
		r.header = MessageHeader{
			Code:          codes.Code(b),
			Length:        uint32(r.hdrSize),
			MessageLength: uint32(total),
		}
		if r.tkl == 0 {
			return r.startBody(r.header, r.hdrSize)
		}
		r.state = frameStateToken
	case frameStateToken:
		r.tok[r.tokGot] = b
		r.tokGot++
		if r.tokGot == r.tkl {
			r.header.Token = r.tok[:r.tkl]
			return r.startBody(r.header, r.hdrSize)
		}
	}
	return nil
}

func (r *FrameReader) startBody(h MessageHeader, hdrSize int) error {
	if r.maxMessageSize > 0 && h.MessageLength > r.maxMessageSize {
		return fmt.Errorf("max message size(%v) was exceeded %v", r.maxMessageSize, h.MessageLength)
	}
	r.header = h
	r.bodyNeed = int(h.MessageLength) - hdrSize
	r.body = make([]byte, 0, r.bodyNeed)
	r.state = frameStateBody
	return nil
}
