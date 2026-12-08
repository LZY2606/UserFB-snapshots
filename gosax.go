/*
Copyright (c) 2024, Nao Yonashiro
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// Package gosax provides a Simple API for XML (SAX) parser for Go.
// It offers efficient, read-only XML parsing with streaming capabilities,
// inspired by quick-xml and other high-performance parsing techniques.
package gosax

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"strconv"
	"unicode/utf8"
)

const (
	eventUnknown = iota
	EventStart
	EventEnd
	EventText
	EventCData
	EventComment
	EventProcessingInstruction
	EventDocType
	EventEOF
)

type Event struct {
	Bytes []byte
	value uint32
}

func (e Event) Type() uint8 {
	return uint8(e.value)
}

type Reader struct {
	reader byteReader
	state  func(*Reader) (Event, error)

	EmitSelfClosingTag bool
	// selfClosing holds the bytes of a self-closing tag whose synthetic
	// EventEnd is returned by the next Event call.
	selfClosing []byte
}

func NewReader(r io.Reader) *Reader {
	return NewReaderSize(r, 2*1024*1024)
}

func NewReaderSize(r io.Reader, bufSize int) *Reader {
	return NewReaderBuf(r, make([]byte, 0, bufSize))
}

func NewReaderBuf(r io.Reader, buf []byte) *Reader {
	var xr Reader
	xr.reader.data = buf
	xr.Reset(r)
	return &xr
}

// Event returns the next Event from the XML stream.
// It returns an Event and any error encountered.
//
// Note: The returned Event object is only valid until the next call to Event.
// The underlying byte slice may be overwritten by subsequent calls.
// If you need to retain the Event data, make a copy before the next Event call.
func (r *Reader) Event() (Event, error) {
	return r.state(r)
}

// InputOffset returns the input stream byte offset of the current reader position.
// The offset gives the location of the end of the most recently returned event
// and the beginning of the next event.
func (r *Reader) InputOffset() int64 {
	return r.reader.base + int64(r.reader.offset)
}

// InputPos returns the line of the current reader position and the 1 based
// input position of the line. The position gives the location of the end of the
// most recently returned event. Lines are terminated by '\n' and columns are
// counted in bytes, so the result does not depend on how the underlying
// io.Reader splits the input or how large the read buffer is.
func (r *Reader) InputPos() (line, column int) {
	return r.reader.line + 1, r.reader.col + 1
}

func (r *Reader) Reset(reader io.Reader) {
	data := r.reader.data
	if data != nil {
		data = data[:0]
	}
	r.reader = byteReader{
		data: data,
		r:    reader,
	}
	r.state = (*Reader).stateInit
	r.EmitSelfClosingTag = false
	r.selfClosing = nil
}

func (r *Reader) stateInit() (Event, error) {
	// remove_utf8_bom
	return r.stateInsideText()
}

func (r *Reader) stateInsideText() (Event, error) {
	end, err := readText(&r.reader)
	if err == io.EOF {
		r.state = (*Reader).stateDone
		if end == 0 {
			return Event{
				value: EventEOF,
			}, nil
		} else {
			w := r.reader.window()
			r.reader.advance(len(w))
			return Event{
				Bytes: w,
				value: EventText,
			}, nil
		}
	}
	if err != nil {
		return Event{}, err
	}
	if end == 0 {
		return r.stateInsideMarkup()
	} else {
		r.state = (*Reader).stateInsideMarkup
		w := r.reader.window()[:end]
		r.reader.advance(len(w))
		return Event{
			Bytes: w,
			value: EventText,
		}, nil
	}
}

var stateChangeMarker = [256]bool{
	'"':  true,
	'\'': true,
	'>':  true,
}

func (r *Reader) stateInsideMarkup() (Event, error) {
	r.state = (*Reader).stateInsideText
	rr := &r.reader
	if rr.offset+1 >= len(rr.data) {
		if rr.extend() == 0 {
			return Event{}, rr.err
		}
	}
	switch w := rr.window(); w[1] {
	case '!':
		if len(w) < 3 {
			if rr.extend() == 0 {
				return Event{}, rr.err
			}
			w = rr.window()
		}
		switch w[2] {
		case '[': // CData
			offset := 3
			for {
				if i := bytes.Index(w[offset:], []byte("]]>")); i >= 0 {
					r.reader.advance(offset + i + 3)
					return Event{
						Bytes: w[:offset+i+3],
						value: EventCData,
					}, nil
				}
				offset = len(w) - 2
				if rr.extend() == 0 {
					return Event{}, rr.err
				}
				w = rr.window()
			}
		case '-': // Comment
			offset := 3
			for {
				if i := bytes.Index(w[offset:], []byte("-->")); i >= 0 {
					r.reader.advance(offset + i + 3)
					return Event{
						Bytes: w[:offset+i+3],
						value: EventComment,
					}, nil
				}
				offset = len(w) - 2
				if rr.extend() == 0 {
					return Event{}, rr.err
				}
				w = rr.window()
			}
		case 'D', 'd': // DocType
			dt := doctypeScanner{}
			for {
				w := rr.window()
				for dt.fed < len(w) {
					if dt.feed(w[dt.fed]) {
						end := dt.fed + 1
						r.reader.advance(end)
						return Event{
							Bytes: w[:end],
							value: EventDocType,
						}, nil
					}
					dt.fed++
				}
				if rr.extend() == 0 {
					return Event{}, rr.err
				}
			}
		default:
			return Event{}, fmt.Errorf("unknown bang type: %c", w[2])
		}
	case '/': // close tag
		offset := 2
		for {
			if i := bytes.IndexByte(w[offset:], '>'); i >= 0 {
				r.reader.advance(offset + i + 1)
				return Event{
					Bytes: w[:offset+i+1],
					value: EventEnd,
				}, nil
			}
			offset = len(w)
			if rr.extend() == 0 {
				return Event{}, rr.err
			}
			w = rr.window()
		}
	case '?': // processing instructions
		offset := 2
		for {
			if i := bytes.Index(w[offset:], []byte("?>")); i >= 0 {
				r.reader.advance(offset + i + 2)
				return Event{
					Bytes: w[:offset+i+2],
					value: EventProcessingInstruction,
				}, nil
			}
			offset = len(w) - 1
			if rr.extend() == 0 {
				return Event{}, rr.err
			}
			w = rr.window()
		}
	default:
		const (
			splat uint64 = 0x0101010101010101
			v1           = '"' * splat
			v2           = '>' * splat
			v3           = '\'' * splat
		)
		state := byte('>')
		offset := 1
		for {
			for offset < len(w) {
				if state == '>' {
					for ; offset+8 < len(w); offset += 8 {
						v := binary.LittleEndian.Uint64(w[offset : offset+8])
						if hasZeroByte(v^v1) || hasZeroByte(v^v2) || hasZeroByte(v^v3) {
							break
						}
					}
					p := -1
					var ch byte
					for i, c := range w[offset:] {
						if stateChangeMarker[c] {
							p = i
							ch = c
							break
						}
					}
					if p >= 0 {
						if ch == '>' {
							if r.EmitSelfClosingTag && w[offset+p-1] == '/' {
								tag := w[:offset+p+1]
								r.selfClosing = tag
								r.reader.advance(len(tag))
								r.state = (*Reader).stateSelfClosingTag
							} else {
								r.reader.advance(offset + p + 1)
							}
							return Event{
								Bytes: w[:offset+p+1],
								value: EventStart,
							}, nil
						} else {
							state = ch
							offset += p + 1
						}
					} else {
						break
					}
				} else {
					if i := bytes.IndexByte(w[offset:], state); i >= 0 {
						offset += i + 1
						state = '>'
					} else {
						break
					}
				}
			}
			offset = len(w)
			if rr.extend() == 0 {
				return Event{}, rr.err
			}
			w = rr.window()
		}
	}
}

func (r *Reader) stateSelfClosingTag() (Event, error) {
	r.state = (*Reader).stateInsideText
	b := r.selfClosing
	r.selfClosing = nil
	return Event{
		Bytes: b,
		value: EventEnd,
	}, nil
}

func (r *Reader) stateDone() (Event, error) {
	return Event{
		value: EventEOF,
	}, nil
}

func hasZeroByte(x uint64) bool {
	const (
		lo uint64 = 0x0101010101010101
		hi uint64 = 0x8080808080808080
	)
	return (x-lo) & ^x & hi != 0
}

var doctypeCommentPrefix = []byte("<!--")

// doctypeScanner locates the closing '>' of a <!DOCTYPE ...> declaration
// incrementally. It is fed the declaration bytes in order and keeps its
// nesting/quote/comment state across reads, so feeding it one byte at a
// time or in arbitrary chunks yields exactly the same end offset as a
// single whole-buffer scan.
//
// The declaration is a stack of markup constructs: the opening '<' of the
// DOCTYPE contributes one level, and every nested construct inside an
// optional internal subset (<!ELEMENT ...>, <!-- ... -->, ...) contributes
// its own '<' and closing '>'. Bytes inside quoted strings and comments
// are ignored for nesting purposes.
type doctypeScanner struct {
	// fed is the number of window bytes already fed to feed.
	fed int
	// depth is the number of currently open markup constructs.
	depth int
	// quote is the active quote byte ('"' or '\'') inside a quoted string.
	quote byte
	// inComment reports that the scanner is inside a <!-- ... --> comment.
	inComment bool
	// dashes counts consecutive '-' bytes at the end of comment text.
	dashes int
	// commentOpen is the matched prefix length of "<!--" in normal state.
	commentOpen int
	// afterLt reports that the previous byte in normal state was '<', so a
	// following '?' opens a processing instruction.
	afterLt bool
	// inPI reports that the scanner is inside a <? ... ?> processing
	// instruction.
	inPI bool
	// piQuestion reports that a '?' was seen at the end of PI text.
	piQuestion bool
}

// feed processes one byte of the DOCTYPE declaration. It returns true when
// c is the final '>' that closes the whole declaration.
func (s *doctypeScanner) feed(c byte) bool {
	if s.inComment {
		if c == '-' {
			s.dashes++
			return false
		}
		if c == '>' && s.dashes >= 2 {
			// The closing '>' of the comment closes the markup construct
			// opened by its '<'.
			s.inComment = false
			s.dashes = 0
			s.depth--
			return s.depth == 0
		}
		s.dashes = 0
		return false
	}
	if s.inPI {
		if c == '?' {
			s.piQuestion = true
			return false
		}
		if c == '>' && s.piQuestion {
			// The closing '>' of the PI closes the construct opened by '<'.
			s.inPI = false
			s.piQuestion = false
			s.depth--
			return s.depth == 0
		}
		s.piQuestion = false
		return false
	}
	if s.quote != 0 {
		if c == s.quote {
			s.quote = 0
		}
		return false
	}

	if s.afterLt {
		s.afterLt = false
		if c == '?' {
			s.inPI = true
			s.commentOpen = 0
			return false
		}
	}

	// Match the "<!--" opener so '>' bytes inside comment bodies do not
	// affect the nesting depth.
	if c == doctypeCommentPrefix[s.commentOpen] {
		s.commentOpen++
		if s.commentOpen == len(doctypeCommentPrefix) {
			s.inComment = true
			s.dashes = 0
			s.commentOpen = 0
			// The opener's '<' was already counted as a markup '<' below.
		}
	} else {
		s.commentOpen = 0
		if c == doctypeCommentPrefix[0] {
			s.commentOpen = 1
		}
	}

	switch c {
	case '"', '\'':
		s.quote = c
	case '<':
		s.depth++
		s.afterLt = true
	case '>':
		s.depth--
		return s.depth == 0
	}
	return false
}

func readText(r *byteReader) (int, error) {
	offset := 0
	for {
		w := r.window()
		if i := bytes.IndexByte(w[offset:], '<'); i >= 0 {
			return offset + i, nil
		}
		offset = len(w)
		if r.extend() == 0 {
			return offset, r.err
		}
	}
}

// Name extracts the name from an XML tag.
// It returns the name and the remaining bytes.
func Name(b []byte) ([]byte, []byte) {
	if len(b) > 1 && b[0] == '<' {
		b = b[1:]
	}
	if len(b) > 1 && b[0] == '/' {
		b = b[1:]
	}
	if len(b) > 1 && b[len(b)-1] == '>' {
		b = b[:len(b)-1]
	}
	if len(b) > 1 && b[len(b)-1] == '/' {
		b = b[:len(b)-1]
	}
	for i, c := range b {
		if whitespace[c] {
			return b[:i], b[i+1:]
		}
	}
	return b, nil
}

type Attribute struct {
	Key   []byte
	Value []byte
}

// NextAttribute extracts the next attribute from an XML tag.
// It returns the Attribute and the remaining bytes.
func NextAttribute(b []byte) (Attribute, []byte, error) {
	i := 0
	for ; i < len(b) && whitespace[b[i]]; i++ {
	}
	if i == len(b) {
		return Attribute{}, nil, nil
	}
	keyStart := i
	for ; i < len(b) && !whitespace[b[i]] && b[i] != '='; i++ {
	}
	if i == len(b) {
		return Attribute{Key: b[keyStart:]}, nil, nil
	}
	key := b[keyStart:i]
	for ; i < len(b) && whitespace[b[i]]; i++ {
	}
	if i == len(b) {
		return Attribute{Key: key}, nil, nil
	}
	if b[i] != '=' {
		return Attribute{Key: key}, b[i:], nil
	}
	i++
	for ; i < len(b) && whitespace[b[i]]; i++ {
	}
	if i == len(b) {
		return Attribute{Key: key}, nil, fmt.Errorf("attribute value not found")
	}
	if b[i] == '"' {
		valueEnd := i + 1 + bytes.IndexByte(b[i+1:], '"') + 1
		value := b[i:valueEnd]
		return Attribute{Key: key, Value: value}, b[valueEnd:], nil
	}
	if b[i] == '\'' {
		valueEnd := i + 1 + bytes.IndexByte(b[i+1:], '\'') + 1
		value := b[i:valueEnd]
		return Attribute{Key: key, Value: value}, b[valueEnd:], nil
	}
	return Attribute{}, nil, fmt.Errorf("invalid attribute value: %c", b[i])
}

var whitespace = [256]bool{
	' ':  true,
	'\r': true,
	'\n': true,
	'\t': true,
}

// Unescape decodes XML entity references in a byte slice.
// It returns the unescaped bytes and any error encountered.
func Unescape(b []byte) ([]byte, error) {
	p := indexUnescape(b)
	if p < 0 {
		return b, nil
	}
	begin := 0
	cur := p
	for {
		if b[p] == '&' {
			var escaped []byte
			for i := 2; i < 13 && p+i < len(b); i++ {
				if b[p+i] == ';' {
					escaped = b[p+1 : p+i]
					break
				}
			}
			if len(escaped) <= 1 {
				return nil, fmt.Errorf("invalid escape sequence")
			}
			if cur != p && begin != p {
				cur += copy(b[cur:], b[begin:p])
			}
			if escaped[0] == '#' {
				var x uint64
				var err error
				if escaped[1] == 'x' {
					x, err = strconv.ParseUint(string(escaped[2:]), 16, 32)
				} else {
					x, err = strconv.ParseUint(string(escaped[1:]), 10, 32)
				}
				if err != nil {
					return nil, fmt.Errorf("invalid char reference: %w", err)
				}
				cur += utf8.EncodeRune(b[cur:], rune(x))
			} else {
				switch string(escaped) {
				case "lt":
					b[cur] = '<'
				case "gt":
					b[cur] = '>'
				case "amp":
					b[cur] = '&'
				case "apos":
					b[cur] = '\''
				case "quot":
					b[cur] = '"'
				default:
					return nil, fmt.Errorf("invalid escape sequence: %q", string(escaped))
				}
				cur++
			}
			begin = p + len(escaped) + 2
		} else {
			if cur != p && begin != p {
				cur += copy(b[cur:], b[begin:p])
			}
			b[cur] = '\n'
			cur++
			begin = p + 1
			if p+1 < len(b) && b[p+1] == '\n' {
				begin += 1
			}
		}
		if i := indexUnescape(b[begin:]); i >= 0 {
			p = begin + i
		} else {
			break
		}
	}
	if len(b) != begin {
		cur += copy(b[cur:], b[begin:])
	}
	return b[:cur], nil
}

func indexUnescape(s []byte) int {
	const (
		splat uint64 = 0x0101010101010101
		v1           = '&' * splat
		v2           = '\r' * splat
	)
	offset := 0
	for len(s) >= 8 {
		v := binary.LittleEndian.Uint64(s[:8])
		if hasZeroByte(v^v1) || hasZeroByte(v^v2) {
			break
		}
		s = s[8:]
		offset += 8
	}
	for i, c := range s {
		if c == '&' || c == '\r' {
			return offset + i
		}
	}
	return -1
}
