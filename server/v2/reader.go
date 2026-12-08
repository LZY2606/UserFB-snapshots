// Licensed to Elasticsearch B.V. under one or more contributor
// license agreements. See the NOTICE file distributed with
// this work for additional information regarding copyright
// ownership. Elasticsearch B.V. licenses this file to you under
// the Apache License, Version 2.0 (the "License"); you may
// not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing,
// software distributed under the License is distributed on an
// "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
// KIND, either express or implied.  See the License for the
// specific language governing permissions and limitations
// under the License.

package v2

import (
	"bufio"
	"crypto/tls"
	"encoding/binary"
	"io"
	"net"
	"time"

	"github.com/klauspost/compress/zlib"

	"github.com/elastic/go-lumber/lj"
	"github.com/elastic/go-lumber/log"
	protocol "github.com/elastic/go-lumber/protocol/v2"
)

type reader struct {
	conn          net.Conn
	in            *bufio.Reader
	tlsState      *tls.ConnectionState
	decoder       jsonDecoder
	remoteAddr    string
	buf           []byte
	timeout       time.Duration
	maxWindowSize uint32

	// Reusable scratch headers. They are fixed-size arrays owned by the
	// reader (which lives for one connection and is driven by a single
	// read loop); slicing them avoids moving per-frame header arrays to the
	// heap through interface reads.
	winHdr [6]byte
	hdr2   [2]byte
	hdr4   [4]byte
	hdr8   [8]byte
	event  interface{}
	drain  [128]byte

	// Reusable state for compressed frames. One connection carries many
	// windows and frames; recycling the zlib decoder (together with its
	// flate decompressor and sliding history) keeps the per-frame allocation
	// count low for high-frequency single-event windows.
	zr      zlibDecoder
	bounded boundedReader
}

type jsonDecoder func([]byte, interface{}) error

// zlibDecoder is the subset of the vendored zlib reader implemented by the
// concrete decoder returned by zlib.NewReader.
type zlibDecoder interface {
	io.Reader
	io.Closer
	Reset(r io.Reader, dict []byte) error
}

// boundedReader limits reads to n bytes of the underlying reader so that
// decompression read-ahead can never cross the declared length of a
// compressed frame. It implements io.ByteReader, which makes the zlib and
// flate layers consume it directly instead of wrapping it in a fresh
// bufio.Reader per frame.
type boundedReader struct {
	r io.Reader
	n int64
}

func (b *boundedReader) reset(r io.Reader, n uint32) {
	b.r = r
	b.n = int64(n)
}

func (b *boundedReader) Read(p []byte) (int, error) {
	if b.n <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > b.n {
		p = p[:b.n]
	}
	n, err := b.r.Read(p)
	b.n -= int64(n)
	return n, err
}

func (b *boundedReader) ReadByte() (byte, error) {
	if b.n <= 0 {
		return 0, io.EOF
	}
	if br, ok := b.r.(io.ByteReader); ok {
		c, err := br.ReadByte()
		if err == nil {
			b.n--
		}
		return c, err
	}
	var one [1]byte
	if _, err := io.ReadFull(b, one[:]); err != nil {
		return 0, err
	}
	return one[0], nil
}

func newReader(c net.Conn, to time.Duration, maxWindowSize uint32, jsonDecoder jsonDecoder) *reader {
	r := &reader{
		conn:          c,
		in:            bufio.NewReader(c),
		decoder:       jsonDecoder,
		remoteAddr:    c.RemoteAddr().String(),
		buf:           make([]byte, 0, 64),
		timeout:       to,
		maxWindowSize: maxWindowSize,
	}

	if tlsConn, ok := c.(*tls.Conn); ok {
		s := tlsConn.ConnectionState()
		r.tlsState = &s
	}
	return r
}

func (r *reader) ReadBatch() (*lj.Batch, error) {
	// 1. read window size
	win := r.winHdr[:]
	_ = r.conn.SetReadDeadline(time.Time{}) // wait for next batch without timeout
	if err := readFull(r.in, win); err != nil {
		return nil, err
	}

	if win[0] != protocol.CodeVersion || win[1] != protocol.CodeWindowSize {
		log.Printf("Expected window frame. Received %v", win[0:2])
		return nil, ErrProtocolError
	}

	count := binary.BigEndian.Uint32(win[2:])
	if count == 0 {
		return nil, nil
	}
	if r.maxWindowSize > 0 && count > r.maxWindowSize {
		log.Printf("Window size %d exceeds maximum %d", count, r.maxWindowSize)
		return nil, ErrWindowTooLarge
	}

	if err := r.conn.SetReadDeadline(time.Now().Add(r.timeout)); err != nil {
		return nil, err
	}

	// 2. read all frames belonging to the window. A window may be laid out as
	// any sequence of plain JSON data frames and compressed frames, each
	// compressed frame holding any number of data frames. The window is
	// complete only once count events have been collected and the last frame
	// has been fully consumed.
	events := make([]interface{}, 0, int(count))
	if err := r.readWindow(r.in, count, &events); err != nil {
		log.Printf("readEvents failed with: %v", err)
		return nil, err
	}

	return lj.NewBatchWithSourceMetadata(events, r.remoteAddr, r.tlsState), nil
}

// readWindow reads the outer frames of one window until count events have
// been appended to events.
func (r *reader) readWindow(in io.Reader, count uint32, events *[]interface{}) error {
	for uint32(len(*events)) < count {
		hdr := r.hdr2[:]
		if err := readFull(in, hdr); err != nil {
			return err
		}

		if hdr[0] != protocol.CodeVersion {
			log.Println("Event protocol version error")
			return ErrProtocolError
		}

		switch hdr[1] {
		case protocol.CodeJSONDataFrame:
			event, err := r.readJSONEvent(in)
			if err != nil {
				log.Printf("failed to read json event with: %v\n", err)
				return err
			}
			*events = append(*events, event)
		case protocol.CodeCompressed:
			if err := r.readTopCompressed(events); err != nil {
				return err
			}
		default:
			log.Printf("Unknown frame type: %v", hdr[1])
			return ErrProtocolError
		}
	}
	return nil
}

// readTopCompressed reads a compressed frame directly from the connection
// reader and appends the events decoded from its zlib payload. The zlib
// decoder and its buffers are reused across frames on this connection.
func (r *reader) readTopCompressed(events *[]interface{}) error {
	hdr := r.hdr4[:]
	if err := readFull(r.in, hdr); err != nil {
		return err
	}

	payloadSz := binary.BigEndian.Uint32(hdr)
	r.bounded.reset(r.in, payloadSz)

	if r.zr == nil {
		zr, err := zlib.NewReader(&r.bounded)
		if err != nil {
			log.Printf("Failed to initialized zlib reader %v\n", err)
			return err
		}
		r.zr = zr.(zlibDecoder)
	} else if err := r.zr.Reset(&r.bounded, nil); err != nil {
		log.Printf("Failed to reset zlib reader %v\n", err)
		return err
	}

	if err := r.readInnerFrames(r.zr, events); err != nil {
		_ = r.zr.Close()
		return err
	}
	if err := r.zr.Close(); err != nil {
		return err
	}

	// Consume any bytes inside the declared compressed length that follow
	// the zlib stream (some shippers append extra data after the zlib data).
	return r.drainBounded()
}

// readInnerFrames reads the data frames carried inside a decompressed
// compressed-frame payload. The sequence ends at the end of the zlib stream
// rather than at the window event count, because one compressed frame may
// hold only part of a window.
func (r *reader) readInnerFrames(in io.Reader, events *[]interface{}) error {
	for {
		hdr := r.hdr2[:]
		if err := readFull(in, hdr); err != nil {
			// io.EOF with no partial header means the zlib stream ended right
			// after a complete frame. Anything else (partial header, truncated
			// payload, checksum or decompression error) is bad data.
			if err == io.EOF {
				return nil
			}
			return err
		}

		if hdr[0] != protocol.CodeVersion {
			log.Println("Event protocol version error")
			return ErrProtocolError
		}

		switch hdr[1] {
		case protocol.CodeJSONDataFrame:
			event, err := r.readJSONEvent(in)
			if err != nil {
				log.Printf("failed to read json event with: %v\n", err)
				return err
			}
			*events = append(*events, event)
		case protocol.CodeCompressed:
			// Nested compressed frame. The pooled decoder is already in use
			// by the caller, so decode the nested frame with a fresh reader.
			if err := r.readNestedCompressed(in, events); err != nil {
				return err
			}
		default:
			log.Printf("Unknown frame type inside compressed frame: %v", hdr[1])
			return ErrProtocolError
		}
	}
}

// readNestedCompressed handles a compressed frame nested inside another
// compressed payload. It mirrors the historical per-frame decoder setup.
func (r *reader) readNestedCompressed(in io.Reader, events *[]interface{}) error {
	hdr := r.hdr4[:]
	if err := readFull(in, hdr); err != nil {
		return err
	}

	payloadSz := binary.BigEndian.Uint32(hdr)
	limit := io.LimitReader(in, int64(payloadSz))
	zr, err := zlib.NewReader(limit)
	if err != nil {
		log.Printf("Failed to initialized zlib reader %v\n", err)
		return err
	}

	if err := r.readInnerFrames(zr, events); err != nil {
		_ = zr.Close()
		return err
	}
	if err := zr.Close(); err != nil {
		return err
	}

	// consume final bytes from limit reader
	for {
		var tmp [16]byte
		if _, err := limit.Read(tmp[:]); err != nil {
			if err != io.EOF {
				return err
			}
			break
		}
	}
	return nil
}

// drainBounded discards the bytes still covered by the current bounded
// reader after the zlib stream has been fully consumed.
func (r *reader) drainBounded() error {
	for r.bounded.n > 0 {
		n, err := r.bounded.Read(r.drain[:])
		if n > 0 {
			continue
		}
		if err != nil && err != io.EOF {
			return err
		}
		return nil
	}
	return nil
}

func (r *reader) readJSONEvent(in io.Reader) (interface{}, error) {
	hdr := r.hdr8[:]
	if err := readFull(in, hdr); err != nil {
		return nil, err
	}

	payloadSz := int(binary.BigEndian.Uint32(hdr[4:]))
	if payloadSz > len(r.buf) {
		r.buf = make([]byte, payloadSz)
	}

	buf := r.buf[:payloadSz]
	if err := readFull(in, buf); err != nil {
		return nil, err
	}

	// Reuse one interface slot: passing &r.event through the decoder's
	// function value otherwise moves the slot to the heap per event. The
	// decoded value is copied into the batch's events slice before the next
	// event is read.
	r.event = nil
	if err := r.decoder(buf, &r.event); err != nil {
		return nil, err
	}
	return r.event, nil
}

func readFull(in io.Reader, buf []byte) error {
	_, err := io.ReadFull(in, buf)
	return err
}
