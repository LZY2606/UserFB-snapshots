// Copyright ©2024 The bíogo Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package bam

import (
	"bytes"
	"errors"
	"io"
	"testing"

	"github.com/biogo/hts/bgzf"
)

// TestTruncationErrors checks that truncated BAM input is reported as
// io.ErrUnexpectedEOF and never results in a panic or records that were
// not completely present in the input.
func TestTruncationErrors(t *testing.T) {
	valid := bamHG00096_1000

	// Learn how many records the complete file holds.
	full, err := NewReader(bytes.NewReader(valid), 1)
	if err != nil {
		t.Fatalf("NewReader: %v", err)
	}
	var want int
	for {
		_, err := full.Read()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("Read: %v", err)
		}
		want++
	}
	full.Close()

	// Find block boundaries by walking the BGZF member sizes so that
	// cuts land both inside and between blocks.
	bounds := memberBoundaries(valid)

	check := func(cut int) {
		defer func() {
			if r := recover(); r != nil {
				t.Fatalf("panic for truncation at %d: %v", cut, r)
			}
		}()
		br, err := NewReader(bytes.NewReader(valid[:cut]), 1)
		n := 0
		if err == nil {
			for {
				_, err = br.Read()
				if err != nil {
					break
				}
				n++
				if n > want {
					t.Fatalf("truncation at %d returned more than %d records", cut, want)
				}
			}
		}
		// A cut that removes the trailing BGZF EOF marker is reported as
		// a truncation, whether or not it falls on a member boundary.
		if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("truncation at %d: got error %v, want io.ErrUnexpectedEOF", cut, err)
		}
	}

	// Cuts within the header payload and at each block boundary, as well
	// as a byte either side of every boundary.
	for _, cut := range []int{1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 28, 32, 40, 48, 56, 64, 80, 100, 128, 160, 200, 256} {
		if cut < len(valid) {
			check(cut)
		}
	}
	for _, b := range bounds {
		for _, cut := range []int{b - 1, b, b + 1} {
			if cut > 0 && cut < len(valid) {
				check(cut)
			}
		}
	}
	for _, cut := range []int{len(valid) - 40, len(valid) - 30, len(valid) - 28, len(valid) - 27, len(valid) - 20, len(valid) - 10, len(valid) - 2, len(valid) - 1} {
		if cut > 0 {
			check(cut)
		}
	}
}

// TestRecordBlockSizeHandling checks that a record declaring a block size
// that cannot describe a record is reported as a format error rather than as
// truncation or a clean end of stream.
func TestRecordBlockSizeHandling(t *testing.T) {
	payload := testPayload(t)
	header := testHeaderLen(payload)

	for _, size := range []int32{0, -1, 1, int32(bamFixedRemainder - 1), int32(bamFixedRemainder - 4)} {
		data := append([]byte(nil), payload[:header]...)
		data = append(data, byte(size), byte(size>>8), byte(size>>16), byte(size>>24))
		br, err := NewReader(bytes.NewReader(compressPayload(t, data)), 1)
		if err != nil {
			if errors.Is(err, io.ErrUnexpectedEOF) {
				t.Errorf("record size %d: unexpected io.ErrUnexpectedEOF: %v", size, err)
			}
			continue
		}
		_, err = br.Read()
		if err == nil || err == io.EOF || errors.Is(err, io.ErrUnexpectedEOF) {
			t.Errorf("record size %d: got error %v, want a format error", size, err)
		}
	}
}

// TestRecordInconsistentData checks that records whose internal field lengths
// disagree with the record block size are reported as format errors, not as
// truncation or a clean end of stream.
func TestRecordInconsistentData(t *testing.T) {
	payload := testPayload(t)
	header := testHeaderLen(payload)
	rec := payload[header:]

	for _, test := range []struct {
		name   string
		offset int
		value  int32
	}{
		{name: "nLen beyond block", offset: 4 + 8, value: 255},
		{name: "nCigar beyond block", offset: 4 + 12, value: 0xffff},
		{name: "lSeq beyond block", offset: 4 + 16, value: 1 << 30},
		{name: "lSeq negative", offset: 4 + 16, value: -1},
		{name: "refID out of range", offset: 4, value: 1 << 20},
		{name: "mateRefID out of range", offset: 4 + 20, value: 1 << 20},
	} {
		data := append([]byte(nil), payload...)
		putLE(data[header+test.offset:], test.value)
		br, err := NewReader(bytes.NewReader(compressPayload(t, data)), 1)
		if err != nil {
			t.Errorf("%s: unexpected error creating reader: %v", test.name, err)
			continue
		}
		n, err := 0, error(nil)
		for err == nil && n <= len(rec) {
			_, err = br.Read()
			n++
		}
		if err == nil || err == io.EOF || errors.Is(err, io.ErrUnexpectedEOF) {
			t.Errorf("%s: got error %v, want a format error", test.name, err)
		}
	}
}

// memberBoundaries returns the file offsets at which each BGZF member in b
// ends, by walking the member size fields.
func memberBoundaries(b []byte) []int {
	var bounds []int
	for off := 0; off+18 <= len(b); {
		xlen := int(b[off+10]) | int(b[off+11])<<8
		if off+12+xlen > len(b) {
			break
		}
		size := 0
		extra := b[off+12 : off+12+xlen]
		for i := 0; i+4 <= len(extra); {
			sl := int(extra[i+2]) | int(extra[i+3])<<8
			if extra[i] == 'B' && extra[i+1] == 'C' && sl == 2 && i+6 <= len(extra) {
				size = (int(extra[i+4]) | int(extra[i+5])<<8) + 1
			}
			i += 4 + sl
		}
		if size <= 0 || off+size > len(b) {
			break
		}
		off += size
		bounds = append(bounds, off)
	}
	return bounds
}

func putLE(b []byte, v int32) {
	b[0] = byte(v)
	b[1] = byte(v >> 8)
	b[2] = byte(v >> 16)
	b[3] = byte(v >> 24)
}

func compressPayload(t *testing.T, payload []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bgzf.NewWriter(&buf, 1)
	if _, err := w.Write(payload); err != nil {
		t.Fatalf("Write: %v", err)
	}
	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	return buf.Bytes()
}

func testPayload(t *testing.T) []byte {
	t.Helper()
	r, err := bgzf.NewReader(bytes.NewReader(bamHG00096_1000), 1)
	if err != nil {
		t.Fatalf("NewReader: %v", err)
	}
	var buf bytes.Buffer
	if _, err := buf.ReadFrom(r); err != nil {
		t.Fatalf("ReadFrom: %v", err)
	}
	return buf.Bytes()
}

func testHeaderLen(payload []byte) int {
	i := 8 + int(int32(payload[4])|int32(payload[5])<<8|int32(payload[6])<<16|int32(payload[7])<<24)
	nref := int(int32(payload[i]) | int32(payload[i+1])<<8 | int32(payload[i+2])<<16 | int32(payload[i+3])<<24)
	i += 4
	for j := 0; j < nref; j++ {
		ln := int(int32(payload[i]) | int32(payload[i+1])<<8 | int32(payload[i+2])<<16 | int32(payload[i+3])<<24)
		i += 4 + ln + 4
	}
	return i
}
