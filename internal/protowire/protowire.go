// Copyright 2015 The etcd Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Package protowire is a tiny subset of the protobuf wire format used by the
// WAL record types in this module.
package protowire

import (
	"encoding/binary"
	"errors"
)

var ErrTruncated = errors.New("protowire: truncated message")
var ErrBadTag = errors.New("protowire: invalid field tag")

const (
	VarintType = 0
	BytesType  = 2
)

func AppendTag(b []byte, num int, typ int) []byte {
	return binary.AppendUvarint(b, uint64(num)<<3|uint64(typ))
}

func AppendVarint(b []byte, num int, v uint64) []byte {
	b = AppendTag(b, num, VarintType)
	return binary.AppendUvarint(b, v)
}

func AppendBytes(b []byte, num int, v []byte) []byte {
	b = AppendTag(b, num, BytesType)
	b = binary.AppendUvarint(b, uint64(len(v)))
	return append(b, v...)
}

func SizeVarint(v uint64) int {
	n := 1
	for v >= 0x80 {
		v >>= 7
		n++
	}
	return n
}

// Field is a single decoded field.
type Field struct {
	Num   int
	Type  int
	Int   uint64
	Bytes []byte
}

// Next decodes one field from b and returns the remaining bytes.
func Next(b []byte) (Field, []byte, error) {
	var f Field
	tag, n := binary.Uvarint(b)
	if n <= 0 {
		return f, nil, ErrTruncated
	}
	b = b[n:]
	f.Num = int(tag >> 3)
	f.Type = int(tag & 7)
	if f.Num == 0 {
		return f, nil, ErrBadTag
	}
	switch f.Type {
	case VarintType:
		v, n := binary.Uvarint(b)
		if n <= 0 {
			return f, nil, ErrTruncated
		}
		f.Int = v
		return f, b[n:], nil
	case BytesType:
		l, n := binary.Uvarint(b)
		if n <= 0 || uint64(len(b)-n) < l {
			return f, nil, ErrTruncated
		}
		f.Bytes = b[n : n+int(l)]
		return f, b[n+int(l):], nil
	default:
		return f, nil, ErrBadTag
	}
}
