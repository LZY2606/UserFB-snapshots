// Copyright 2014-2022 Ulrich Kunitz. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package xz

import (
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/ulikunitz/xz/lzma"
)

func readTestFile(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("testdata", "replay", name))
	if err != nil {
		t.Fatalf("ReadFile(%q) error %s", name, err)
	}
	return data
}

// TestReplayCorrupt checks that damaged files are rejected.
func TestReplayCorrupt(t *testing.T) {
	for _, name := range []string{
		"blocks-cut.xz", "chunk-props.xz", "cut.xz",
	} {
		t.Run(name, func(t *testing.T) {
			data := readTestFile(t, name)
			r, err := NewReader(bytes.NewReader(data))
			if err == nil {
				_, err = io.Copy(io.Discard, r)
			}
			if err == nil {
				t.Fatalf("no error for corrupt file %q", name)
			}
			t.Logf("%s: error %s", name, err)
		})
	}
}

// TestReplayDictCap checks that a dictionary size exceeding the
// configured limit is reported with *lzma.ErrDictSize before the
// memory is allocated.
func TestReplayDictCap(t *testing.T) {
	data := readTestFile(t, "dict-huge.xz")

	r, err := ReaderConfig{}.NewReader(bytes.NewReader(data))
	if err == nil {
		_, err = io.Copy(io.Discard, r)
	}
	var ds *lzma.ErrDictSize
	if !errors.As(err, &ds) {
		t.Fatalf("error %v; want *lzma.ErrDictSize", err)
	}
	if ds.ConfigDictCap != 128<<20 {
		t.Errorf("ConfigDictCap %d; want %d", ds.ConfigDictCap,
			128<<20)
	}

	// With a sufficient limit the file decodes and must not allocate
	// the declared 3 GiB dictionary.
	runtime.GC()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	r, err = ReaderConfig{DictCap: 1<<32 - 1}.NewReader(
		bytes.NewReader(data))
	if err != nil {
		t.Fatalf("NewReader error %s", err)
	}
	n, err := io.Copy(io.Discard, r)
	runtime.ReadMemStats(&m1)
	if err != nil {
		t.Fatalf("Read error %s", err)
	}
	if n != 300 {
		t.Errorf("decoded %d bytes; want 300", n)
	}
	if alloc := m1.TotalAlloc - m0.TotalAlloc; alloc > 16<<20 {
		t.Errorf("allocated %d bytes; want less than 16 MiB", alloc)
	}
}

// TestReplayNotes9 checks that a file compressed with xz -9 (64 MiB
// dictionary) decodes correctly with small memory usage.
func TestReplayNotes9(t *testing.T) {
	data := readTestFile(t, "notes-9.xz")
	runtime.GC()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	r, err := NewReader(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("NewReader error %s", err)
	}
	out, err := io.ReadAll(r)
	runtime.ReadMemStats(&m1)
	if err != nil {
		t.Fatalf("Read error %s", err)
	}
	if len(out) != 300 {
		t.Errorf("decoded %d bytes; want 300", len(out))
	}
	if alloc := m1.TotalAlloc - m0.TotalAlloc; alloc > 16<<20 {
		t.Errorf("allocated %d bytes; want less than 16 MiB", alloc)
	}
}

// TestTruncatedStream checks that a stream truncated at a block
// boundary returns an error instead of a prefix of the data.
func TestTruncatedStream(t *testing.T) {
	var buf bytes.Buffer
	w, err := NewWriter(&buf)
	if err != nil {
		t.Fatalf("NewWriter error %s", err)
	}
	if _, err = w.Write([]byte("hello world")); err != nil {
		t.Fatalf("Write error %s", err)
	}
	if err = w.Close(); err != nil {
		t.Fatalf("Close error %s", err)
	}
	data := buf.Bytes()
	for _, n := range []int{0, HeaderLen, len(data) - 1, len(data) - 12} {
		r, err := NewReader(bytes.NewReader(data[:n]))
		if err == nil {
			_, err = io.Copy(io.Discard, r)
		}
		if err == nil {
			t.Errorf("no error for stream truncated to %d bytes", n)
		}
	}
}
