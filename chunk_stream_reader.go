//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import (
	"io"

	"github.com/pkg/errors"
)

// payloadBufferDoublingLimit is the threshold up to which the payload buffer
// doubles on growth. Past it, buffers grow by exactly the missing amount so a
// peer advertising (but never sending) huge messages cannot make idle chunk
// streams hold large allocations.
const payloadBufferDoublingLimit = 8 * 1024

type ChunkStreamReader struct {
	basicHeader   chunkBasicHeader
	messageHeader chunkMessageHeader

	timestamp       uint32
	timestampDelta  uint32
	messageLength   uint32 // max, 24bits
	messageTypeID   byte
	messageStreamID uint32

	// initialized becomes true once a type 0 header has established the
	// stream's message state. inProgress tracks whether chunks are filling a
	// message that has not reached its declared length yet.
	initialized bool
	inProgress  bool
	completed   bool

	// payload holds the bytes received for the message currently being
	// assembled. It grows only as chunks arrive, never up to the declared
	// message length, and is reused across messages on the same chunk stream.
	payload []byte
	wpos    int
	rpos    int
}

// Read serves the assembled message payload to the message decoder. The wire
// position is independent of how much of the payload is consumed here.
func (r *ChunkStreamReader) Read(b []byte) (int, error) {
	if r.rpos >= r.wpos {
		return 0, io.EOF
	}
	n := copy(b, r.payload[r.rpos:r.wpos])
	r.rpos += n
	return n, nil
}

// beginMessage applies a freshly decoded chunk header to the stream state.
// It must be called before the chunk payload is read.
func (r *ChunkStreamReader) beginMessage(fmt byte) error {
	switch fmt {
	case 0:
		r.timestamp = r.messageHeader.timestamp
		r.timestampDelta = 0
		r.messageLength = r.messageHeader.messageLength
		r.messageTypeID = r.messageHeader.messageTypeID
		r.messageStreamID = r.messageHeader.messageStreamID
		r.startNewMessage()

	case 1:
		if !r.initialized {
			return errors.New("rtmp: type 1 chunk received without preceding type 0 header")
		}
		r.timestampDelta = r.messageHeader.timestampDelta
		r.messageLength = r.messageHeader.messageLength
		r.messageTypeID = r.messageHeader.messageTypeID
		// The delta is applied when the message is complete, see finish.
		r.startNewMessage()

	case 2:
		if !r.initialized {
			return errors.New("rtmp: type 2 chunk received without preceding type 0 header")
		}
		r.timestampDelta = r.messageHeader.timestampDelta
		// The delta is applied when the message is complete, see finish.
		r.startNewMessage()

	case 3:
		if !r.initialized {
			return errors.New("rtmp: type 3 chunk received without preceding type 0 header")
		}
		if r.inProgress {
			// Continuation of the message currently being assembled: all
			// header state, timestamp included, is reused.
			return nil
		}
		// A new message repeating the previous message's header. Its delta is
		// applied when the message is complete, see finish.
		r.startNewMessage()

	default:
		return errors.Errorf("rtmp: unsupported chunk format type: %d", fmt)
	}

	r.initialized = true
	return nil
}

func (r *ChunkStreamReader) startNewMessage() {
	r.inProgress = true
	r.completed = false
	r.payload = r.payload[:0]
	r.wpos = 0
	r.rpos = 0
}

// remaining reports how many payload bytes the message still needs.
func (r *ChunkStreamReader) remaining() int {
	return int(r.messageLength) - r.wpos
}

// reserve grows the payload buffer so that n more bytes fit. Growth is
// incremental: an unfinished message advertised as ~16 MiB only costs the
// bytes actually received.
func (r *ChunkStreamReader) reserve(n int) {
	need := r.wpos + n
	if need <= cap(r.payload) {
		r.payload = r.payload[:need]
		return
	}

	newCap := cap(r.payload) * 2
	if newCap < need {
		newCap = need
	}
	if cap(r.payload) >= payloadBufferDoublingLimit {
		newCap = need
	}

	buf := make([]byte, need, newCap)
	copy(buf, r.payload[:r.wpos])
	r.payload = buf
}

// appendChunk reads exactly n payload bytes for the current chunk.
func (r *ChunkStreamReader) appendChunk(src *ChunkStreamerReader, n int) error {
	if n == 0 {
		return nil
	}
	r.reserve(n)
	if err := src.readFull(r.payload[r.wpos : r.wpos+n]); err != nil {
		return err
	}
	r.wpos += n
	return nil
}

// finish marks a fully assembled message and applies its timestamp delta.
// The delta is accounted for once per message (type 0 resets it to zero), so
// fragmented messages keep the previous timestamp until they complete.
// uint32 wrap-around at the 32-bit boundary is intentional.
func (r *ChunkStreamReader) finish() {
	r.timestamp += r.timestampDelta
	r.inProgress = false
	r.completed = true
}
