/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"bufio"
	"bytes"
	"context"
	"io"
	"time"
)

// Event holds all of the event source fields
type Event struct {
	timestamp time.Time
	ID        []byte
	Data      []byte
	Event     []byte
	Retry     []byte
	Comment   []byte
}

func (e *Event) hasContent() bool {
	return len(e.ID) > 0 || len(e.Data) > 0 || len(e.Event) > 0 || len(e.Retry) > 0
}

// EventStreamReader scans an io.Reader looking for EventStream messages.
//
// The reader implements the text/event-stream line framing rules: CR, LF
// and CRLF all terminate a line and may be mixed freely inside one stream.
// Line endings are normalized to LF in the returned block bytes. An event
// block is handed out as soon as its terminating blank line has been read,
// so a line ending split across two reads never delays delivery and a
// block is never delivered before its blank line arrives.
type EventStreamReader struct {
	r       io.Reader
	maxSize int

	// readArr backs readBuf and blockArr backs block. Embedding the small
	// working buffers in the struct keeps byte-at-a-time framing free of
	// per-reader buffer allocations; block switches to a grown backing
	// array only for unusually large event blocks.
	readArr [4096]byte
	readBuf []byte

	blockArr [4096]byte
	block    []byte

	// rpos/rlen delimit the bytes of readBuf not fed to the framer yet.
	rpos int
	rlen int

	// lineLen is the number of content bytes on the line currently being
	// assembled (excluding line-ending bytes). It is used to recognise the
	// empty line that terminates an event block.
	lineLen int

	// crPending is true immediately after a CR that ended a line; the next
	// LF then belongs to the same CRLF line ending and is consumed without
	// ending another line.
	crPending bool

	// tooLong is set when an event block grows beyond maxSize.
	tooLong bool

	atEOF   bool
	readErr error
}

// NewEventStreamReader creates an instance of EventStreamReader.
func NewEventStreamReader(eventStream io.Reader, maxBufferSize int) *EventStreamReader {
	if maxBufferSize <= 0 {
		maxBufferSize = 1 << 16
	}
	readSize := 4096
	if maxBufferSize < readSize {
		readSize = maxBufferSize
	}
	e := &EventStreamReader{
		r:       eventStream,
		maxSize: maxBufferSize,
	}
	e.readBuf = e.readArr[:readSize]
	e.block = e.blockArr[:0]
	return e
}

// ReadEvent scans the EventStream for events. It returns the normalized
// bytes of one event block (its field lines, LF terminated). A blank line
// with no preceding field lines yields an empty block. At end of stream a
// trailing block that was not closed by a blank line is returned once,
// matching the previous scanner based behaviour; afterwards io.EOF is
// returned.
func (e *EventStreamReader) ReadEvent() ([]byte, error) {
	for {
		// Drain bytes already read from the underlying reader.
		for e.rpos < e.rlen {
			b := e.readBuf[e.rpos]
			e.rpos++
			ready := e.feed(b)
			e.checkSize()
			if e.tooLong {
				return nil, bufio.ErrTooLong
			}
			if ready {
				block := e.block
				// The caller parses and copies the block synchronously;
				// reuse the backing array for the next block.
				e.block = e.block[:0]
				e.lineLen = 0
				return block, nil
			}
		}

		if e.atEOF {
			// Flush a trailing block that never saw its terminating blank
			// line (the scanner's atEOF branch did the same).
			if len(e.block) > 0 {
				block := e.block
				e.block = e.block[:0]
				e.lineLen = 0
				return block, nil
			}
			if e.readErr != nil && e.readErr != io.EOF {
				if e.readErr == context.Canceled {
					return nil, io.EOF
				}
				return nil, e.readErr
			}
			return nil, io.EOF
		}

		n, err := e.r.Read(e.readBuf)
		e.rpos = 0
		e.rlen = n
		if err != nil {
			e.readErr = err
			if err == io.EOF || n == 0 {
				e.atEOF = true
			}
		}
	}
}

// feed processes one stream byte through the line/block state machine. It
// reports true when a blank line has just completed an event block.
func (e *EventStreamReader) feed(b byte) bool {
	switch {
	case b == '\r':
		// CR is a complete line ending on its own, even if the following
		// LF has not arrived yet. Finalising immediately is what allows a
		// CRLF split across chunks to dispatch the event without waiting.
		blankLine := e.lineLen == 0
		e.lineLen = 0
		e.crPending = true
		if blankLine {
			return true
		}
		e.block = append(e.block, '\n')
		e.checkSize()
		return false

	case b == '\n' && e.crPending:
		// Second half of a CRLF ending: the CR already ended the line and
		// normalized it to LF, so this byte is consumed only.
		e.crPending = false
		return false

	case b == '\n':
		blankLine := e.lineLen == 0
		e.lineLen = 0
		if blankLine {
			return true
		}
		e.block = append(e.block, '\n')
		e.checkSize()
		return false

	default:
		e.crPending = false
		e.block = append(e.block, b)
		e.lineLen++
		return false
	}
}

func (e *EventStreamReader) checkSize() {
	if e.maxSize > 0 && len(e.block) > e.maxSize {
		e.tooLong = true
	}
}

// lineIterator walks the CR/LF/CRLF-delimited lines of a block without
// allocating. Consecutive line endings yield empty lines, which field
// parsing ignores.
type lineIterator struct {
	data []byte
	pos  int
}

func (it *lineIterator) next() ([]byte, bool) {
	if it.pos >= len(it.data) {
		return nil, false
	}
	start := it.pos
	for it.pos < len(it.data) {
		b := it.data[it.pos]
		if b == '\n' || b == '\r' {
			line := it.data[start:it.pos]
			it.pos++
			if b == '\r' && it.pos < len(it.data) && it.data[it.pos] == '\n' {
				it.pos++ // consume the CRLF pair as one ending
			}
			return line, true
		}
		it.pos++
	}
	return it.data[start:], true
}

// Returns a tuple containing the index of a double newline, and the number of bytes
// represented by that sequence. If no double newline is present, the first value
// will be negative.
//
// Deprecated: retained for compatibility with callers and tests that used
// the previous framing helpers; EventStreamReader no longer uses it.
func containsDoubleNewline(data []byte) (int, int) {
	// Search for each potentially valid sequence of newline characters
	crcr := bytes.Index(data, []byte("\r\r"))
	lflf := bytes.Index(data, []byte("\n\n"))
	crlflf := bytes.Index(data, []byte("\r\n\n"))
	lfcrlf := bytes.Index(data, []byte("\n\r\n"))
	crlfcrlf := bytes.Index(data, []byte("\r\n\r\n"))
	// Find the earliest position of a double newline combination
	minPos := minPosInt(crcr, minPosInt(lflf, minPosInt(crlflf, minPosInt(lfcrlf, crlfcrlf))))
	// Detemine the length of the sequence
	nlen := 2
	if minPos == crlfcrlf {
		nlen = 4
	} else if minPos == crlflf || minPos == lfcrlf {
		nlen = 3
	}
	return minPos, nlen
}

// Returns the minimum non-negative value out of the two values. If both
// are negative, a negative value is returned.
func minPosInt(a, b int) int {
	if a < 0 {
		return b
	}
	if b < 0 {
		return a
	}
	if a > b {
		return b
	}
	return a
}
