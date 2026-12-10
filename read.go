// Copyright (c) 2021 VMware, Inc. or its affiliates. All Rights Reserved.
// Copyright (c) 2012-2021, Sean Treadway, SoundCloud Ltd.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package amqp091

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"time"
)

/*
ReadFrame reads a frame from an input stream and returns an interface that can be cast into
one of the following:

	methodFrame
	PropertiesFrame
	bodyFrame
	heartbeatFrame

2.3.5  frame Details

All frames consist of a header (7 octets), a payload of arbitrary size, and a
'frame-end' octet that detects malformed frames:

	0      1         3             7                  size+7 size+8
	+------+---------+-------------+  +------------+  +-----------+
	| type | channel |     size    |  |  payload   |  | frame-end |
	+------+---------+-------------+  +------------+  +-----------+
	 octet   short         long         size octets       octet

To read a frame, we:
 1. Read the header and check the frame type and channel.
 2. Depending on the frame type, we read the payload and process it.
 3. Read the frame end octet.

In realistic implementations where performance is a concern, we would use
“read-ahead buffering” or

“gathering reads” to avoid doing three separate system calls to read a frame.
*/
func (r *reader) ReadFrame() (frame frame, err error) {
	if br, ok := r.r.(*bufio.Reader); ok {
		var handled bool
		if frame, handled, err = r.readBuffered(br); handled || err != nil {
			return
		}
	}

	var scratch [7]byte

	if _, err = io.ReadFull(r.r, scratch[:7]); err != nil {
		return
	}

	typ := scratch[0]
	channel := binary.BigEndian.Uint16(scratch[1:3])
	size := binary.BigEndian.Uint32(scratch[3:7])

	if r.maxFrameSize != nil {
		// max-frameHeaderSize is safe from underflow only because maxFrameSize,
		// whenever nonzero, is always negotiateFrameSize's floor (frameMinSize,
		// 4096) or higher — see the Store call at Connection.openTune.
		if max := r.maxFrameSize.Load(); max > 0 && size > (max-frameHeaderSize) {
			return nil, ErrFrameTooLarge
		}
	}

	switch typ {
	case frameMethod:
		// Bound the method's fields by the frame size, as parseHeaderFrame does.
		lim := &io.LimitedReader{R: r.r, N: int64(size)}
		bounded := reader{r: lim}
		if frame, err = bounded.parseMethodFrame(channel, size); err != nil {
			return
		}
		// The broker sizes a method frame to match its fields, so payload
		// bytes left after them mean the frame is malformed.
		if lim.N > 0 {
			return nil, ErrFrame
		}

	case frameHeader:
		if frame, err = r.parseHeaderFrame(channel, size); err != nil {
			return
		}

	case frameBody:
		if frame, err = r.parseBodyFrame(channel, size); err != nil {
			return nil, err
		}

	case frameHeartbeat:
		if frame, err = r.parseHeartbeatFrame(channel, size); err != nil {
			return
		}

	default:
		return nil, ErrFrame
	}

	if _, err = io.ReadFull(r.r, scratch[:1]); err != nil {
		return nil, err
	}

	if scratch[0] != frameEnd {
		return nil, ErrFrame
	}

	return
}

// readBuffered decodes content header, body and heartbeat frames in place when
// the whole frame is already sitting in the read-ahead buffer, which saves the
// separate reads and small allocations of the general path. It reports
// handled=false, without consuming anything, when the frame is not fully
// buffered yet or is a method frame.
func (r *reader) readBuffered(br *bufio.Reader) (f frame, handled bool, err error) {
	if br.Buffered() < frameHeaderSize-1 {
		return nil, false, nil
	}
	hdr, err := br.Peek(frameHeaderSize - 1)
	if err != nil {
		return nil, false, nil
	}

	typ := hdr[0]
	channel := binary.BigEndian.Uint16(hdr[1:3])
	size := binary.BigEndian.Uint32(hdr[3:7])

	if typ == frameMethod {
		return nil, false, nil
	}
	if r.maxFrameSize != nil {
		if max := r.maxFrameSize.Load(); max > 0 && size > (max-frameHeaderSize) {
			return nil, true, ErrFrameTooLarge
		}
	}

	total := int(size) + frameHeaderSize
	if total < frameHeaderSize || br.Buffered() < total {
		return nil, false, nil
	}

	raw, err := br.Peek(total)
	if err != nil {
		return nil, false, nil
	}
	if raw[total-1] != frameEnd {
		return nil, true, ErrFrame
	}
	payload := raw[frameHeaderSize-1 : total-1]

	switch typ {
	case frameHeader:
		if f, err = parseHeaderPayload(channel, payload); err != nil {
			return nil, true, err
		}
	case frameBody:
		f = &bodyFrame{ChannelId: channel, Body: payload}
	case frameHeartbeat:
		if f, err = r.parseHeartbeatFrame(channel, size); err != nil {
			return nil, true, err
		}
	default:
		return nil, true, ErrFrame
	}

	if _, err = br.Discard(total); err != nil {
		return nil, true, err
	}
	return f, true, nil
}

// cursor walks a frame payload that is already in memory.
type cursor struct {
	p   []byte
	err error
}

func (c *cursor) take(n int) []byte {
	if c.err != nil {
		return nil
	}
	if n < 0 || n > len(c.p) {
		c.err = io.ErrUnexpectedEOF
		c.p = nil
		return nil
	}
	b := c.p[:n:n]
	c.p = c.p[n:]
	return b
}

func (c *cursor) u8() uint8 {
	if b := c.take(1); b != nil {
		return b[0]
	}
	return 0
}

func (c *cursor) u16() uint16 {
	if b := c.take(2); b != nil {
		return binary.BigEndian.Uint16(b)
	}
	return 0
}

func (c *cursor) u32() uint32 {
	if b := c.take(4); b != nil {
		return binary.BigEndian.Uint32(b)
	}
	return 0
}

func (c *cursor) u64() uint64 {
	if b := c.take(8); b != nil {
		return binary.BigEndian.Uint64(b)
	}
	return 0
}

func (c *cursor) shortstr() string {
	return string(c.take(int(c.u8())))
}

func (c *cursor) longstr() []byte {
	n := c.u32()
	if n > (^uint32(0) >> 1) {
		c.err = ErrSyntax
		return nil
	}
	return c.take(int(n))
}

func (c *cursor) field(depth int) any {
	typ := c.u8()
	if c.err != nil {
		return nil
	}
	switch typ {
	case 't':
		return c.u8() != 0
	case 'B':
		return c.u8()
	case 'b':
		return int8(c.u8())
	case 's':
		return int16(c.u16())
	case 'u':
		return c.u16()
	case 'I':
		return int32(c.u32())
	case 'i':
		return c.u32()
	case 'l':
		return int64(c.u64())
	case 'f':
		return math.Float32frombits(c.u32())
	case 'd':
		return math.Float64frombits(c.u64())
	case 'D':
		scale := c.u8()
		return Decimal{Scale: scale, Value: int32(c.u32())}
	case 'S':
		return string(c.longstr())
	case 'T':
		return time.Unix(int64(c.u64()), 0)
	case 'x':
		n := int32(c.u32())
		if n < 0 {
			c.err = ErrSyntax
			return nil
		}
		return c.take(int(n))
	case 'A':
		return c.array(depth + 1)
	case 'F':
		return c.table(depth + 1)
	case 'V':
		return nil
	}
	c.err = ErrSyntax
	return nil
}

func (c *cursor) table(depth int) Table {
	if depth > maxFieldDepth {
		c.err = ErrSyntax
		return nil
	}
	nested := cursor{p: c.longstr()}
	if c.err != nil {
		return nil
	}
	table := make(Table)
	for len(nested.p) > 0 && nested.err == nil {
		key := nested.shortstr()
		value := nested.field(depth)
		if nested.err != nil {
			break
		}
		if len(table) >= maxContainerElements {
			nested.err = ErrSyntax
			break
		}
		table[key] = value
	}
	if nested.err != nil {
		c.err = nested.err
		return nil
	}
	return table
}

func (c *cursor) array(depth int) []any {
	if depth > maxFieldDepth {
		c.err = ErrSyntax
		return nil
	}
	nested := cursor{p: c.longstr()}
	if c.err != nil {
		return nil
	}
	var arr []any
	for len(nested.p) > 0 && nested.err == nil {
		v := nested.field(depth)
		if nested.err != nil {
			break
		}
		if len(arr) >= maxContainerElements {
			nested.err = ErrSyntax
			break
		}
		arr = append(arr, v)
	}
	if nested.err != nil {
		c.err = nested.err
		return nil
	}
	return arr
}

func parseHeaderPayload(channel uint16, payload []byte) (frame, error) {
	c := cursor{p: payload}
	hf := &headerFrame{ChannelId: channel}

	hf.ClassId = c.u16()
	hf.weight = c.u16()
	hf.Size = c.u64()
	flags := c.u16()

	p := &hf.Properties
	if hasProperty(flags, flagContentType) {
		p.ContentType = c.shortstr()
	}
	if hasProperty(flags, flagContentEncoding) {
		p.ContentEncoding = c.shortstr()
	}
	if hasProperty(flags, flagHeaders) {
		p.Headers = c.table(0)
	}
	if hasProperty(flags, flagDeliveryMode) {
		p.DeliveryMode = c.u8()
	}
	if hasProperty(flags, flagPriority) {
		p.Priority = c.u8()
	}
	if hasProperty(flags, flagCorrelationId) {
		p.CorrelationId = c.shortstr()
	}
	if hasProperty(flags, flagReplyTo) {
		p.ReplyTo = c.shortstr()
	}
	if hasProperty(flags, flagExpiration) {
		p.Expiration = c.shortstr()
	}
	if hasProperty(flags, flagMessageId) {
		p.MessageId = c.shortstr()
	}
	if hasProperty(flags, flagTimestamp) {
		p.Timestamp = time.Unix(int64(c.u64()), 0)
	}
	if hasProperty(flags, flagType) {
		p.Type = c.shortstr()
	}
	if hasProperty(flags, flagUserId) {
		p.UserId = c.shortstr()
	}
	if hasProperty(flags, flagAppId) {
		p.AppId = c.shortstr()
	}
	if hasProperty(flags, flagReserved1) {
		p.reserved1 = c.shortstr()
	}

	if c.err != nil {
		return nil, c.err
	}
	return hf, nil
}

// readAllocChunk caps how far readBytes allocates ahead of data confirmed
// present on the wire, so a fabricated length field cannot force a large
// allocation on its own.
const readAllocChunk = 64 * 1024

func min64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

// readBytes reads exactly n bytes, growing the buffer in readAllocChunk
// increments so it never allocates far ahead of confirmed data.
func readBytes(r io.Reader, n int64) ([]byte, error) {
	if n < 0 {
		return nil, ErrSyntax
	}

	buf := make([]byte, 0, min64(n, readAllocChunk))
	for int64(len(buf)) < n {
		chunk := int(min64(n-int64(len(buf)), readAllocChunk))
		old := len(buf)

		// append grows the backing array with Go's amortized (roughly
		// doubling) strategy, so repeated chunks don't each re-copy the
		// entire buffer read so far.
		buf = append(buf, make([]byte, chunk)...)

		if _, err := io.ReadFull(r, buf[old:]); err != nil {
			return nil, err
		}
	}
	return buf, nil
}

func readShortstr(r io.Reader) (v string, err error) {
	var length uint8
	if err = binary.Read(r, binary.BigEndian, &length); err != nil {
		return
	}

	bytes, err := readBytes(r, int64(length))
	if err != nil {
		return
	}
	return string(bytes), nil
}

func readLongstr(r io.Reader) (v string, err error) {
	var length uint32
	if err = binary.Read(r, binary.BigEndian, &length); err != nil {
		return
	}

	// slices can't be longer than max int32 value
	if length > (^uint32(0) >> 1) {
		return "", ErrSyntax
	}

	bytes, err := readBytes(r, int64(length))
	if err != nil {
		return
	}
	return string(bytes), nil
}

func readDecimal(r io.Reader) (v Decimal, err error) {
	if err = binary.Read(r, binary.BigEndian, &v.Scale); err != nil {
		return
	}
	if err = binary.Read(r, binary.BigEndian, &v.Value); err != nil {
		return
	}
	return
}

func readTimestamp(r io.Reader) (v time.Time, err error) {
	var sec int64
	if err = binary.Read(r, binary.BigEndian, &sec); err != nil {
		return
	}
	return time.Unix(sec, 0), nil
}

/*
'A': any
'D': Decimal
'F': Table
'I': int32
'S': string
'T': time.Time
'V': nil
'b': int8
'B': byte
'd': float64
'f': float32
'l': int64
'i': uint32
's': int16
'u': uint16
't': bool
'x': []byte
*/
// maxFieldDepth limits how deeply 'A' and 'F' fields may nest, preventing
// unbounded recursion from overflowing the goroutine stack.
const maxFieldDepth = 32

// maxContainerElements limits how many elements/entries readArrayDepth and
// readTableDepth will accept in a single container. AMQP tables/arrays in
// practice hold at most a few hundred entries (message properties, queue
// arguments, policy definitions); this cap rejects the empty-value ('V')
// padding trick that would otherwise amplify wire bytes ~16-40x into heap via
// boxed `any` slice elements / Table map entries.
const maxContainerElements = 8192

func readField(r io.Reader) (v any, err error) {
	return readFieldDepth(r, 0)
}

func readFieldDepth(r io.Reader, depth int) (v any, err error) {
	var typ byte
	if err = binary.Read(r, binary.BigEndian, &typ); err != nil {
		return
	}

	switch typ {
	case 't':
		var value uint8
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value != 0, nil

	case 'B':
		var value [1]byte
		if _, err = io.ReadFull(r, value[0:1]); err != nil {
			return
		}
		return value[0], nil

	case 'b':
		var value int8
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 's':
		var value int16
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'I':
		var value int32
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'l':
		var value int64
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'u':
		var value uint16
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'i':
		var value uint32
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'f':
		var value float32
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'd':
		var value float64
		if err = binary.Read(r, binary.BigEndian, &value); err != nil {
			return
		}
		return value, nil

	case 'D':
		return readDecimal(r)

	case 'S':
		return readLongstr(r)

	case 'A':
		return readArrayDepth(r, depth+1)

	case 'T':
		return readTimestamp(r)

	case 'F':
		return readTableDepth(r, depth+1)

	case 'x':
		var len int32
		if err = binary.Read(r, binary.BigEndian, &len); err != nil {
			return nil, err
		}
		if len < 0 {
			return nil, ErrSyntax
		}

		value, err := readBytes(r, int64(len))
		if err != nil {
			return nil, err
		}
		return value, nil

	case 'V':
		return nil, nil
	}

	return nil, ErrSyntax
}

/*
Field tables are long strings that contain packed name-value pairs.  The
name-value pairs are encoded as short string defining the name, and octet
defining the values type and then the value itself.   The valid field types for
tables are an extension of the native integer, bit, string, and timestamp
types, and are shown in the grammar.  Multi-octet integer fields are always
held in network byte order.
*/
func readTable(r io.Reader) (table Table, err error) {
	return readTableDepth(r, 0)
}

func readTableDepth(r io.Reader, depth int) (table Table, err error) {
	if depth > maxFieldDepth {
		return nil, ErrSyntax
	}

	var nested bytes.Buffer
	var str string

	if str, err = readLongstr(r); err != nil {
		return
	}

	nested.WriteString(str)

	table = make(Table)

	for nested.Len() > 0 {
		var key string
		var value any

		if key, err = readShortstr(&nested); err != nil {
			return
		}

		if value, err = readFieldDepth(&nested, depth); err != nil {
			return
		}

		if len(table) >= maxContainerElements {
			return nil, ErrSyntax
		}

		table[key] = value
	}

	return
}

func readArray(r io.Reader) (arr []any, err error) {
	return readArrayDepth(r, 0)
}

func readArrayDepth(r io.Reader, depth int) (arr []any, err error) {
	if depth > maxFieldDepth {
		return nil, ErrSyntax
	}

	var size uint32

	if err = binary.Read(r, binary.BigEndian, &size); err != nil {
		return nil, err
	}

	// size is the encoded blob's byte length, not the element count of arr.
	// Cap it like readLongstr's length to reject clearly invalid values.
	if size > math.MaxInt32 {
		return nil, ErrSyntax
	}

	var (
		lim   = &io.LimitedReader{R: r, N: int64(size)}
		field any
	)

	for {
		if field, err = readFieldDepth(lim, depth); err != nil {
			if err == io.EOF {
				break
			}
			return nil, err
		}

		if len(arr) >= maxContainerElements {
			return nil, ErrSyntax
		}

		arr = append(arr, field)
	}

	return arr, nil
}

// Checks if this bit mask matches the flags bitset
func hasProperty(mask uint16, prop int) bool {
	return int(mask)&prop > 0
}

func (r *reader) parseHeaderFrame(channel uint16, size uint32) (frame frame, err error) {
	hf := &headerFrame{
		ChannelId: channel,
	}

	lim := &io.LimitedReader{R: r.r, N: int64(size)}

	if err = binary.Read(lim, binary.BigEndian, &hf.ClassId); err != nil {
		return
	}

	if err = binary.Read(lim, binary.BigEndian, &hf.weight); err != nil {
		return
	}

	if err = binary.Read(lim, binary.BigEndian, &hf.Size); err != nil {
		return
	}

	var flags uint16

	if err = binary.Read(lim, binary.BigEndian, &flags); err != nil {
		return
	}

	if hasProperty(flags, flagContentType) {
		if hf.Properties.ContentType, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagContentEncoding) {
		if hf.Properties.ContentEncoding, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagHeaders) {
		if hf.Properties.Headers, err = readTable(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagDeliveryMode) {
		if err = binary.Read(lim, binary.BigEndian, &hf.Properties.DeliveryMode); err != nil {
			return
		}
	}
	if hasProperty(flags, flagPriority) {
		if err = binary.Read(lim, binary.BigEndian, &hf.Properties.Priority); err != nil {
			return
		}
	}
	if hasProperty(flags, flagCorrelationId) {
		if hf.Properties.CorrelationId, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagReplyTo) {
		if hf.Properties.ReplyTo, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagExpiration) {
		if hf.Properties.Expiration, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagMessageId) {
		if hf.Properties.MessageId, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagTimestamp) {
		if hf.Properties.Timestamp, err = readTimestamp(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagType) {
		if hf.Properties.Type, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagUserId) {
		if hf.Properties.UserId, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagAppId) {
		if hf.Properties.AppId, err = readShortstr(lim); err != nil {
			return
		}
	}
	if hasProperty(flags, flagReserved1) {
		if hf.Properties.reserved1, err = readShortstr(lim); err != nil {
			return
		}
	}

	// Drain any bytes remaining in the frame payload that were not consumed
	// by property parsing (e.g. padding added by other AMQP implementations).
	if lim.N > 0 {
		if _, err = io.CopyN(io.Discard, lim, lim.N); err != nil {
			return
		}
	}

	return hf, nil
}

func (r *reader) parseBodyFrame(channel uint16, size uint32) (frame frame, err error) {
	bf := &bodyFrame{
		ChannelId: channel,
	}

	if bf.Body, err = readBytes(r.r, int64(size)); err != nil {
		return nil, err
	}

	return bf, nil
}

var errHeartbeatPayload = errors.New("heartbeats should not have a payload")
var errHeartbeatChannel = errors.New("heartbeats must be sent on channel 0")

func (r *reader) parseHeartbeatFrame(channel uint16, size uint32) (frame frame, err error) {
	// Per the AMQP 0-9-1 spec, heartbeats are only ever sent on channel 0.
	if channel != 0 {
		return nil, errHeartbeatChannel
	}

	hf := &heartbeatFrame{
		ChannelId: channel,
	}

	if size > 0 {
		return nil, errHeartbeatPayload
	}

	return hf, nil
}
