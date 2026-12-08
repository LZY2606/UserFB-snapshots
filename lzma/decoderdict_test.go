// Copyright 2014-2022 Ulrich Kunitz. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package lzma

import (
	"testing"
)

func TestNewDecoderDict(t *testing.T) {
	if _, err := newDecoderDict(0); err == nil {
		t.Fatalf("no error for zero dictionary capacity")
	}
	if _, err := newDecoderDict(8); err != nil {
		t.Fatalf("error %s", err)
	}
}

func TestDecoderDictSegments(t *testing.T) {
	const capacity = 3 * dictSegSize
	d, err := newDecoderDict(capacity)
	if err != nil {
		t.Fatalf("newDecoderDict error %s", err)
	}
	// Fill the dictionary with more than twice its capacity to
	// force segment allocation and deallocation.
	p := make([]byte, 7*dictSegSize+13)
	for i := range p {
		p[i] = byte(i)
	}
	off := 0
	for off < len(p) {
		n := dictSegSize/2 + 1
		if n > len(p)-off {
			n = len(p) - off
		}
		k, err := d.Write(p[off : off+n])
		if err != nil {
			t.Fatalf("Write error %s", err)
		}
		off += k
		q := make([]byte, k)
		if _, err = d.Read(q); err != nil {
			t.Fatalf("Read error %s", err)
		}
		if got, want := string(q), string(p[off-k:off]); got != want {
			t.Fatalf("read %q; want %q", got, want)
		}
	}
	if d.pos() != int64(len(p)) {
		t.Fatalf("pos %d; want %d", d.pos(), len(p))
	}
	if dl := d.dictLen(); dl != capacity {
		t.Fatalf("dictLen %d; want %d", dl, capacity)
	}
	// The last capacity bytes must be accessible through byteAt.
	for dist := 1; dist <= capacity; dist++ {
		got := d.byteAt(dist)
		want := p[len(p)-dist]
		if got != want {
			t.Fatalf("byteAt(%d) = %#x; want %#x", dist, got, want)
		}
	}
	if got := d.byteAt(capacity + 1); got != 0 {
		t.Fatalf("byteAt(%d) = %#x; want 0", capacity+1, got)
	}
	// A match with the maximum distance must be writable.
	if err = d.writeMatch(capacity, 10); err != nil {
		t.Fatalf("writeMatch error %s", err)
	}
	q := make([]byte, 10)
	if _, err = d.Read(q); err != nil {
		t.Fatalf("Read error %s", err)
	}
	if got, want := string(q), string(p[len(p)-capacity:][:10]); got != want {
		t.Fatalf("read %q; want %q", got, want)
	}
	// Reset must make the dictionary history inaccessible.
	d.Reset()
	if dl := d.dictLen(); dl != 0 {
		t.Fatalf("dictLen after Reset %d; want 0", dl)
	}
	if got := d.byteAt(1); got != 0 {
		t.Fatalf("byteAt(1) after Reset = %#x; want 0", got)
	}
}

func TestDecoderDictWriteMatchOverlap(t *testing.T) {
	d, err := newDecoderDict(4096)
	if err != nil {
		t.Fatalf("newDecoderDict error %s", err)
	}
	if err = d.WriteByte('a'); err != nil {
		t.Fatalf("WriteByte error %s", err)
	}
	if err = d.writeMatch(2, 3); err == nil {
		t.Fatalf("no error for distance exceeding dictionary")
	}
	if err = d.writeMatch(1, 5); err != nil {
		t.Fatalf("writeMatch error %s", err)
	}
	q := make([]byte, 6)
	if _, err = d.Read(q); err != nil {
		t.Fatalf("Read error %s", err)
	}
	if got, want := string(q), "aaaaaa"; got != want {
		t.Fatalf("read %q; want %q", got, want)
	}
}

