//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package tag

import (
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
	"math"
	"time"
	"unicode/utf8"

	"github.com/yutopp/go-amf0"
)

// maxScriptDataDepth bounds the nesting depth of objects, ECMA arrays and
// strict arrays inside a script data tag. Metadata found in the wild nests
// only a handful of levels; absurdly deep values are rejected instead of
// exhausting the stack or memory of the process.
const maxScriptDataDepth = 128

// maxScriptDataPrealloc bounds how much capacity is allocated up front for
// a strict array. The declared element count is untrusted input (a hostile
// stream can claim millions of elements), so slices are grown as elements
// are actually decoded instead of being allocated from the declared count.
const maxScriptDataPrealloc = 1024

func DecodeScriptData(r io.Reader, data *ScriptData) error {
	dec := &scriptDataDecoder{r: r}

	kv := make(map[string]amf0.ECMAArray)
	for {
		key, err := dec.decodeKey()
		if err != nil {
			if err == io.EOF {
				break
			}
			return fmt.Errorf("failed to decode key: %w", err)
		}

		value, err := dec.decodeTopLevelValue()
		if err != nil {
			return fmt.Errorf("failed to decode value: %w", err)
		}

		kv[key] = value
	}

	data.Objects = kv

	return nil
}

// scriptDataDecoder decodes the subset of AMF0 which can appear in a
// script data tag. All reads go through io.ReadFull, so the result never
// depends on how the underlying reader chunks its data.
type scriptDataDecoder struct {
	r io.Reader
}

// decodeKey decodes a key of a top-level key/value pair. It returns
// io.EOF when the stream ends cleanly between pairs.
func (dec *scriptDataDecoder) decodeKey() (string, error) {
	marker, err := dec.readU8()
	if err != nil {
		return "", err // io.EOF means no more pairs
	}
	if amf0.Marker(marker) == amf0.MarkerString {
		return dec.readUTF8()
	}

	// The key must be a string. Still try to decode the unexpected value,
	// so that a truncated value is reported as such.
	if _, err := dec.decodeValueBody(amf0.Marker(marker), 0); err != nil {
		return "", err
	}

	return "", &amf0.NotAssignableError{
		Message: "Not string type",
	}
}

// decodeTopLevelValue decodes the value of a top-level key/value pair,
// which has to be representable as an amf0.ECMAArray.
func (dec *scriptDataDecoder) decodeTopLevelValue() (amf0.ECMAArray, error) {
	marker, err := dec.readU8()
	if err != nil {
		return nil, wrapEOF(err)
	}

	switch amf0.Marker(marker) {
	case amf0.MarkerEcmaArray:
		return dec.decodeECMAArrayBody(0)

	case amf0.MarkerObject:
		m := make(amf0.ECMAArray)
		if err := dec.decodeObjectProperties(0, m); err != nil {
			return nil, err
		}
		return m, nil

	default:
		return nil, &amf0.NotAssignableError{
			Message: "Not ECMA array or object type",
		}
	}
}

// decodeValue decodes a single AMF0 value marker and its body.
func (dec *scriptDataDecoder) decodeValue(depth int) (interface{}, error) {
	marker, err := dec.readU8()
	if err != nil {
		return nil, wrapEOF(err)
	}

	return dec.decodeValueBody(amf0.Marker(marker), depth)
}

func (dec *scriptDataDecoder) decodeValueBody(marker amf0.Marker, depth int) (interface{}, error) {
	switch marker {
	case amf0.MarkerNumber:
		return dec.readDouble()

	case amf0.MarkerBoolean:
		b, err := dec.readU8()
		if err != nil {
			return nil, wrapEOF(err)
		}
		return b != 0, nil

	case amf0.MarkerString:
		return dec.readUTF8()

	case amf0.MarkerObject:
		if err := checkScriptDataDepth(depth); err != nil {
			return nil, err
		}
		m := make(map[string]interface{})
		if err := dec.decodeObjectProperties(depth+1, m); err != nil {
			return nil, err
		}
		return m, nil

	case amf0.MarkerNull:
		return nil, nil

	case amf0.MarkerEcmaArray:
		if err := checkScriptDataDepth(depth); err != nil {
			return nil, err
		}
		return dec.decodeECMAArrayBody(depth + 1)

	case amf0.MarkerStrictArray:
		if err := checkScriptDataDepth(depth); err != nil {
			return nil, err
		}
		return dec.decodeStrictArrayBody(depth + 1)

	case amf0.MarkerDate:
		unixMs, err := dec.readDouble()
		if err != nil {
			return nil, err
		}
		if _, err := dec.readU16(); err != nil { // timezone (not supported)
			return nil, wrapEOF(err)
		}
		return time.Unix(int64(unixMs)/1000, int64(unixMs)%1000*int64(time.Millisecond)).In(time.UTC), nil

	case amf0.MarkerObjectEnd:
		return nil, amf0.ErrObjectEndMarker

	case amf0.MarkerUnsupported:
		return nil, &amf0.UnsupportedError{}

	default:
		return nil, &amf0.UnexpectedMarkerError{
			Marker: uint8(marker),
		}
	}
}

// decodeObjectProperties decodes key/value pairs terminated by an
// object-end marker into m.
func (dec *scriptDataDecoder) decodeObjectProperties(depth int, m map[string]interface{}) error {
	for {
		key, err := dec.readUTF8()
		if err != nil {
			return err
		}

		if key == "" {
			marker, err := dec.readU8()
			if err != nil {
				return wrapEOF(err)
			}
			if amf0.Marker(marker) != amf0.MarkerObjectEnd {
				return &amf0.DecodeError{
					Message: "Not ended with object-end",
				}
			}
			return nil
		}

		value, err := dec.decodeValue(depth)
		if err != nil {
			return err
		}

		m[key] = value
	}
}

// decodeECMAArrayBody decodes the body of an ECMA array. The declared
// element count is only a hint and is intentionally not trusted.
func (dec *scriptDataDecoder) decodeECMAArrayBody(depth int) (amf0.ECMAArray, error) {
	if _, err := dec.readU32(); err != nil { // element count hint (ignored)
		return nil, wrapEOF(err)
	}

	m := make(amf0.ECMAArray)
	if err := dec.decodeObjectProperties(depth, m); err != nil {
		return nil, err
	}

	return m, nil
}

// decodeStrictArrayBody decodes the body of a strict array. Elements are
// decoded and appended one by one; the declared length is never used to
// preallocate storage.
func (dec *scriptDataDecoder) decodeStrictArrayBody(depth int) ([]interface{}, error) {
	length, err := dec.readU32()
	if err != nil {
		return nil, wrapEOF(err)
	}

	prealloc := length
	if prealloc > maxScriptDataPrealloc {
		prealloc = maxScriptDataPrealloc
	}
	arr := make([]interface{}, 0, prealloc)

	for i := uint32(0); i < length; i++ {
		value, err := dec.decodeValue(depth)
		if err != nil {
			return nil, err
		}
		arr = append(arr, value)
	}

	return arr, nil
}

func checkScriptDataDepth(depth int) error {
	if depth > maxScriptDataDepth {
		return fmt.Errorf("nesting of script data is too deep: Max = %d", maxScriptDataDepth)
	}
	return nil
}

func (dec *scriptDataDecoder) readU8() (uint8, error) {
	var buf [1]byte
	if _, err := io.ReadFull(dec.r, buf[:]); err != nil {
		return 0, err
	}

	return buf[0], nil
}

func (dec *scriptDataDecoder) readU16() (uint16, error) {
	var buf [2]byte
	if _, err := io.ReadFull(dec.r, buf[:]); err != nil {
		return 0, wrapEOF(err)
	}

	return binary.BigEndian.Uint16(buf[:]), nil
}

func (dec *scriptDataDecoder) readU32() (uint32, error) {
	var buf [4]byte
	if _, err := io.ReadFull(dec.r, buf[:]); err != nil {
		return 0, wrapEOF(err)
	}

	return binary.BigEndian.Uint32(buf[:]), nil
}

func (dec *scriptDataDecoder) readDouble() (float64, error) {
	var buf [8]byte
	if _, err := io.ReadFull(dec.r, buf[:]); err != nil {
		return 0, wrapEOF(err)
	}

	return math.Float64frombits(binary.BigEndian.Uint64(buf[:])), nil
}

func (dec *scriptDataDecoder) readUTF8() (string, error) {
	l, err := dec.readU16()
	if err != nil {
		return "", err
	}
	if l == 0 {
		return "", nil // empty
	}

	buf := make([]byte, l)
	if _, err := io.ReadFull(dec.r, buf); err != nil {
		return "", wrapEOF(err)
	}

	if !utf8.Valid(buf) {
		return "", &amf0.DecodeError{
			Message: "Invalid utf8 sequence",
			Dump:    hex.Dump(buf),
		}
	}

	return string(buf), nil
}
