package coder

import (
	"fmt"

	"github.com/plgd-dev/go-coap/v3/message"
)

// Frame is one complete CoAP over TCP message (RFC 8323 section 3.2) as
// reassembled by a FrameReader.
type Frame struct {
	Header MessageHeader
	// Body holds the options and the payload of the message. It slices the
	// FrameReader's internal reassembly buffer and is only valid until the
	// next call to Feed; callers must decode/copy it before feeding more
	// bytes.
	Body []byte
}

// FrameReader reassembles CoAP over TCP frames from a byte stream that is
// delivered in arbitrary pieces. The frame header is decoded once its bytes
// have accumulated, instead of re-parsing the buffered data after every
// read.
//
// The assembly buffer and the Frame returned by Feed are reused between
// frames to keep the receive path allocation-light. Feed consumes only the
// prefix of p that belongs to the current frame; any trailing bytes are left
// for the caller to pass to Feed again.
type FrameReader struct {
	maxMessageSize uint32

	// raw accumulates the bytes of the frame currently being assembled, from
	// its first header byte through the end of the payload. The backing array
	// is retained and reused for the next frame once a frame is returned.
	raw []byte

	// header is the decoded header of the frame held in raw. Its Token slice
	// points into raw.
	header MessageHeader
	// headerLen is the number of header bytes (first byte through token).
	headerLen int
	// frameLen is the total frame length once the header is decoded; zero
	// while the header is still being accumulated.
	frameLen int

	// frame is the reusable Frame handed out by Feed.
	frame Frame
}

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

// Reset drops any partially received frame and returns the reader to its
// initial state. The reusable assembly buffer's capacity is kept.
func (r *FrameReader) Reset() {
	r.raw = r.raw[:0]
	r.header = MessageHeader{}
	r.headerLen = 0
	r.frameLen = 0
	r.frame = Frame{}
}

// Feed consumes bytes of p and returns how many of them were used. When the
// consumed bytes complete a frame, the frame is returned; the caller must be
// done with it before calling Feed again.
func (r *FrameReader) Feed(p []byte) (int, *Frame, error) {
	if len(p) == 0 {
		return 0, nil, nil
	}
	used := 0

	// Phase 1: accumulate the complete header. The header length is fixed by
	// the first byte (the length nibble selects the extended-length width and
	// the low nibble is TKL), so no header byte is consumed more than once
	// and the big-endian extended length is parsed by DecodeHeader.
	if r.frameLen == 0 {
		if len(r.raw) == 0 {
			r.raw = append(r.raw, p[0])
			p = p[1:]
			used++
			if int(r.raw[0]&0x0f) > message.MaxTokenSize {
				return used, nil, message.ErrInvalidTokenLen
			}
		}
		hdrLen := 1 + extendedLengthSize(r.raw[0]>>4) + 1 + int(r.raw[0]&0x0f)
		if len(r.raw) < hdrLen {
			n := hdrLen - len(r.raw)
			if n > len(p) {
				n = len(p)
			}
			r.raw = append(r.raw, p[:n]...)
			p = p[n:]
			used += n
		}
		if len(r.raw) < hdrLen {
			return used, nil, nil
		}

		var h MessageHeader
		n, err := DefaultCoder.DecodeHeader(r.raw, &h)
		if err != nil {
			return used, nil, err
		}
		if h.MessageLength > messageMaxLen {
			return used, nil, ErrMessageTooLong
		}
		if r.maxMessageSize > 0 && h.MessageLength > r.maxMessageSize {
			return used, nil, fmt.Errorf("max message size(%v) was exceeded %v", r.maxMessageSize, h.MessageLength)
		}
		r.header = h
		r.headerLen = n
		r.frameLen = int(h.MessageLength)
	}

	// Phase 2: accumulate options and payload up to the declared frame length.
	if len(r.raw) < r.frameLen {
		need := r.frameLen - len(r.raw)
		n := len(p)
		if n > need {
			n = need
		}
		r.raw = append(r.raw, p[:n]...)
		used += n
	}
	if len(r.raw) < r.frameLen {
		return used, nil, nil
	}

	// The assembly buffer may have been reallocated while the body arrived,
	// so point the token at the final backing array instead of the slice
	// DecodeHeader produced before the growth.
	tkl := len(r.header.Token)
	if tkl > 0 {
		r.header.Token = r.raw[r.headerLen-tkl : r.headerLen]
	} else {
		r.header.Token = nil
	}

	r.frame.Header = r.header
	r.frame.Body = r.raw[r.headerLen:r.frameLen]
	frame := &r.frame

	// Release the assembled bytes for reuse on the next frame. The returned
	// Frame stays valid for the caller's synchronous decode because the
	// backing array is only overwritten by the next Feed call.
	r.raw = r.raw[:0]
	r.header = MessageHeader{}
	r.headerLen = 0
	r.frameLen = 0
	return used, frame, nil
}
