// Copyright 2026, Joe Tsai. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE.md file.

package bzip2_test

import (
	"bytes"
	stderrors "errors"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"

	"github.com/dsnet/compress"
	"github.com/dsnet/compress/bzip2"
)

// taskGateReader is an io.Reader that only implements Read, forcing the
// decompressor to wrap it with an internal bufio.Reader (the same shape as
// the bzaudit tool and a generic gateway upload stream).
type taskGateReader struct{ b []byte }

func (r *taskGateReader) Read(p []byte) (int, error) {
	if len(r.b) == 0 {
		return 0, io.EOF
	}
	n := copy(p, r.b)
	r.b = r.b[n:]
	return n, nil
}

// taskGateDecode decodes data with a fresh Reader (the gateway opens one
// Reader per upload) and returns everything the caller received plus the
// terminal error.
func taskGateDecode(t *testing.T, data []byte) ([]byte, error) {
	t.Helper()
	zr, err := bzip2.NewReader(&taskGateReader{b: data}, nil)
	if err != nil {
		t.Fatalf("NewReader: %v", err)
	}
	var out bytes.Buffer
	_, err = io.CopyBuffer(&out, zr, make([]byte, 32<<10))
	if cerr := zr.Close(); err == nil && cerr != nil {
		err = cerr
	}
	return out.Bytes(), err
}

// taskGateIsBlockError reports whether err is an acceptable failure for a bad
// block: io.ErrUnexpectedEOF (truncation) or a package error marked corrupted.
func taskGateIsBlockError(err error) bool {
	if err == io.ErrUnexpectedEOF {
		return true
	}
	var ce compress.Error
	return stderrors.As(err, &ce) && ce.IsCorrupted()
}

// TestTaskGateUploadsContract verifies every fixture in testdata/uploads
// against the EXPECTED manifest: valid files decode byte-for-byte, and
// corrupted files deliver exactly the bytes of the blocks that passed
// verification before the bad block, reporting an acceptable block error.
func TestTaskGateUploadsContract(t *testing.T) {
	dir := "../testdata/uploads"
	manifest := map[string]struct {
		verdict string
		bytes   int64
	}{}
	mf, err := os.Open(filepath.Join(dir, "EXPECTED"))
	if err != nil {
		t.Fatalf("open EXPECTED: %v", err)
	}
	manifestText, err := io.ReadAll(mf)
	mf.Close()
	if err != nil {
		t.Fatal(err)
	}
	for _, line := range strings.Split(string(manifestText), "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		fs := strings.Fields(line)
		if len(fs) < 3 {
			t.Fatalf("bad EXPECTED line: %q", line)
		}
		n, err := strconv.ParseInt(fs[2], 10, 64)
		if err != nil {
			t.Fatalf("bad EXPECTED byte count %q: %v", fs[2], err)
		}
		manifest[fs[0]] = struct {
			verdict string
			bytes   int64
		}{fs[1], n}
	}

	files, err := filepath.Glob(filepath.Join(dir, "*.bz2"))
	if err != nil {
		t.Fatal(err)
	}
	if len(files) == 0 {
		t.Fatal("no upload fixtures found")
	}
	seen := map[string]bool{}
	for _, p := range files {
		name := filepath.Base(p)
		seen[name] = true
		exp, ok := manifest[name]
		if !ok {
			t.Errorf("%s: missing EXPECTED entry", name)
			continue
		}
		data, err := os.ReadFile(p)
		if err != nil {
			t.Fatalf("%s: read: %v", name, err)
		}
		out, derr := taskGateDecode(t, data)

		switch exp.verdict {
		case "ok":
			if derr != nil {
				t.Errorf("%s: expected success, got %v", name, derr)
			}
			if int64(len(out)) != exp.bytes {
				t.Errorf("%s: got %d output bytes, want %d", name, len(out), exp.bytes)
			}
		case "error":
			if derr == nil {
				t.Errorf("%s: expected error, but decoded %d bytes", name, len(out))
			} else if !taskGateIsBlockError(derr) {
				t.Errorf("%s: error %v is neither io.ErrUnexpectedEOF nor IsCorrupted", name, derr)
			}
			if int64(len(out)) != exp.bytes {
				t.Errorf("%s: delivered %d bytes before error, want %d (good blocks only)", name, len(out), exp.bytes)
			}
		default:
			t.Fatalf("%s: unknown EXPECTED verdict %q", name, exp.verdict)
		}
	}
	for name := range manifest {
		if !seen[name] {
			t.Errorf("EXPECTED references missing fixture %s", name)
		}
	}
}

// TestTaskGateRoundTripLevels checks that valid streams produced at every
// block size level (1..9), including multi-block payloads and concatenated
// streams, decode back byte-for-byte through fresh Readers.
func TestTaskGateRoundTripLevels(t *testing.T) {
	payloads := map[string][]byte{
		"empty":    nil,
		"tiny":     []byte("the quick brown fox jumps over the lazy dog. "),
		"text200k": bytes.Repeat([]byte("Produced by a test; the quick brown fox. "), 5000),
		"zeros1m":  make([]byte, 1<<20),
		"repeat":   bytes.Repeat([]byte("0123456789ABCDEF"), 20000),
		"random":   taskGateRandom(300000),
	}
	for level := bzip2.BestSpeed; level <= bzip2.BestCompression; level++ {
		for name, raw := range payloads {
			t.Run(name+"-L"+strconv.Itoa(level), func(t *testing.T) {
				comp := taskGateCompress(t, raw, level)
				out, err := taskGateDecode(t, comp)
				if err != nil {
					t.Fatalf("decode: %v", err)
				}
				if !bytes.Equal(out, raw) {
					t.Fatalf("output mismatch: got %d bytes, want %d", len(out), len(raw))
				}
			})
		}
	}

	// Concatenated streams with distinct levels and payloads.
	var joined, want []byte
	for i, lvl := range []int{1, 5, 9, 2} {
		raw := bytes.Repeat([]byte("stream-"+strconv.Itoa(i)+"-payload-"), 2000+i*1000)
		joined = append(joined, taskGateCompress(t, raw, lvl)...)
		want = append(want, raw...)
	}
	out, err := taskGateDecode(t, joined)
	if err != nil {
		t.Fatalf("multi-stream decode: %v", err)
	}
	if !bytes.Equal(out, want) {
		t.Fatalf("multi-stream output mismatch: got %d, want %d", len(out), len(want))
	}
}

func taskGateCompress(t *testing.T, raw []byte, level int) []byte {
	t.Helper()
	var buf bytes.Buffer
	wr, err := bzip2.NewWriter(&buf, &bzip2.WriterConfig{Level: level})
	if err != nil {
		t.Fatalf("NewWriter level %d: %v", level, err)
	}
	if _, err := io.Copy(wr, bytes.NewReader(raw)); err != nil {
		t.Fatalf("compress: %v", err)
	}
	if err := wr.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	return buf.Bytes()
}

func taskGateRandom(n int) []byte {
	r := rand.New(rand.NewSource(42))
	b := make([]byte, n)
	r.Read(b)
	return b
}
