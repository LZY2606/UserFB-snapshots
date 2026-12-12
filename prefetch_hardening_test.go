package prefetch

// Hardening regression tests. Unlike lzxpress_test.go these only depend on
// the standard library, so they run in offline sandboxes as well. They lock
// in the damage handling, stability and output stability guarantees.

import (
	"bytes"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func init() {
	// Match the environment used when the golden fixtures were recorded.
	time.Local = time.UTC
}

// unknownLengthStream is a ReaderAt that deliberately exposes no size,
// modelling a stream wrapper over a disk image or shadow copy.
type unknownLengthStream struct{ data []byte }

func (u *unknownLengthStream) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 || off >= int64(len(u.data)) {
		return 0, io.EOF
	}
	n := copy(p, u.data[off:])
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

func allReaders(t *testing.T, data []byte) map[string]io.ReaderAt {
	t.Helper()
	tmp := filepath.Join(t.TempDir(), "sample.pf")
	if err := os.WriteFile(tmp, data, 0o600); err != nil {
		t.Fatal(err)
	}
	fd, err := os.Open(tmp)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { fd.Close() })
	return map[string]io.ReaderAt{
		"file":           fd,
		"bytes-reader":   bytes.NewReader(data),
		"length-unknown": &unknownLengthStream{data: data},
	}
}

func parseWithoutPanic(t *testing.T, reader io.ReaderAt) (info *PrefetchInfo, err error) {
	t.Helper()
	defer func() {
		if r := recover(); r != nil {
			t.Fatalf("LoadPrefetch panicked: %v", r)
		}
	}()
	return LoadPrefetch(reader)
}

func TestDamagedSamplesAreRejected(t *testing.T) {
	damaged := []string{
		"testdata/damaged/calculator-size.pf",
		"testdata/damaged/devenv-cut.pf",
		"testdata/damaged/ping-count.pf",
	}
	for _, path := range damaged {
		data, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		for name, reader := range allReaders(t, data) {
			info, err := parseWithoutPanic(t, reader)
			if err == nil {
				t.Errorf("%s via %s: damaged file accepted: %+v", path, name, info)
			}
		}
	}
}

func TestBadSignatureError(t *testing.T) {
	data, err := os.ReadFile(
		"test_data/Prefetch/Prefetch.Test/TestFiles/Bad/notAPrefetch.pf")
	if err != nil {
		t.Fatal(err)
	}
	for name, reader := range allReaders(t, data) {
		_, err := parseWithoutPanic(t, reader)
		if err == nil || !strings.Contains(err.Error(), "bad signature") {
			t.Errorf("%s: expected bad signature error, got %v", name, err)
		}
	}
}

// TestValidSamplesParse walks every bundled valid sample through every
// reader type and requires a successful parse.
func TestValidSamplesParse(t *testing.T) {
	root := "test_data/Prefetch/Prefetch.Test/TestFiles"
	count := 0
	err := filepath.Walk(root, func(path string, info os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		if info.IsDir() || !strings.HasSuffix(path, ".pf") ||
			strings.Contains(path, string(filepath.Separator)+"Bad"+string(filepath.Separator)) {
			return nil
		}
		data, readErr := os.ReadFile(path)
		if readErr != nil {
			return readErr
		}
		for name, reader := range allReaders(t, data) {
			parsed, parseErr := parseWithoutPanic(t, reader)
			if parseErr != nil {
				t.Errorf("%s via %s: %v", path, name, parseErr)
				continue
			}
			if parsed == nil || len(parsed.FilesAccessed) == 0 {
				t.Errorf("%s via %s: empty parse result", path, name)
			}
		}
		count++
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	if count < 50 {
		t.Fatalf("expected dozens of samples, walked %d", count)
	}
}

// TestGoldenOutputMatchesFixtures reproduces the goldie based check from
// lzxpress_test.go without the external dependency, using the same
// MarshalIndent formatting.
func TestGoldenOutputMatchesFixtures(t *testing.T) {
	cases := []string{
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win10/CALC.EXE-3FBEF7FD.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win8x/LIVECOMM.EXE-D546E475.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win7/PING.EXE-B29F6629.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/XPPro/MSMSGS.EXE-2B6052DE.pf",
	}
	for _, path := range cases {
		data, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		info, err := parseWithoutPanic(t, bytes.NewReader(data))
		if err != nil {
			t.Fatalf("%s: %v", path, err)
		}
		got, err := json.MarshalIndent(info, " ", " ")
		if err != nil {
			t.Fatal(err)
		}
		want, err := os.ReadFile(filepath.Join("fixtures", filepath.Base(path)+".golden"))
		if err != nil {
			t.Fatal(err)
		}
		if !bytes.Equal(bytes.TrimSpace(got), bytes.TrimSpace(want)) {
			t.Errorf("%s: output differs from golden fixture", path)
		}
	}
}

// TestTruncationIsRejected cuts every sample at many positions and requires
// every truncated variant to be refused.
func TestTruncationIsRejected(t *testing.T) {
	paths := []string{
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win10/DEVENV.EXE-854D7862.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win10/CALC.EXE-3FBEF7FD.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win7/PING.EXE-B29F6629.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/XPPro/MSMSGS.EXE-2B6052DE.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win8x/CALC.EXE-77FDF17F.pf",
	}
	for _, path := range paths {
		orig, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		step := len(orig) / 200
		if step < 1 {
			step = 1
		}
		for cut := 1; cut < len(orig); cut += step {
			if _, err := parseWithoutPanic(t, bytes.NewReader(orig[:cut])); err == nil {
				t.Errorf("%s truncated at %d/%d was accepted", path, cut, len(orig))
			}
		}
	}
}

// TestZeroFilledTailsAreRejected overwrites the tail of each sample with
// zeros and requires the damaged file to be refused, except for cuts that
// only touch bytes that were already zero padding.
func TestZeroFilledTailsAreRejected(t *testing.T) {
	paths := []string{
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win10/DEVENV.EXE-854D7862.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win7/PING.EXE-B29F6629.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/XPPro/MSMSGS.EXE-2B6052DE.pf",
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win8x/CALC.EXE-77FDF17F.pf",
	}
	for _, path := range paths {
		orig, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		for _, fraction := range []float64{0.25, 0.5, 0.75, 0.9} {
			start := int(float64(len(orig)) * fraction)
			damaged := append([]byte(nil), orig...)
			changed := false
			for i := start; i < len(damaged); i++ {
				if damaged[i] != 0 {
					changed = true
				}
				damaged[i] = 0
			}
			if !changed {
				continue // no-op overwrite, indistinguishable from the original
			}
			if _, err := parseWithoutPanic(t, bytes.NewReader(damaged)); err == nil {
				t.Errorf("%s zero-filled from %d was accepted", path, start)
			}
		}
	}
}

// TestDecompressorRejectsImpossibleSizes covers the allocation cap and the
// truncated-input handling of the XPRESS entry points.
func TestDecompressorRejectsImpossibleSizes(t *testing.T) {
	cases := []struct {
		input []byte
		size  int
	}{
		{nil, 1 << 30},                               // huge output, no input
		{make([]byte, 300), 1 << 30},                 // tiny input, huge output
		{make([]byte, 300), maxUncompressedSize + 1}, // over the hard cap
		{[]byte{1, 2, 3}, 1024},                      // far too short for the output
		{make([]byte, 260), 65536},                   // table present, no bit stream
	}
	for i, c := range cases {
		out, err := LZXpressHuffmanDecompress(c.input, c.size)
		if err == nil {
			t.Errorf("case %d: expected error, got %d output bytes", i, len(out))
		}
	}
	if out, err := LZXpressHuffmanDecompress(nil, 0); err != nil || len(out) != 0 {
		t.Errorf("zero size must produce an empty buffer, got %d / %v", len(out), err)
	}
}

// TestCorruptMAMHeaderSizes makes sure a corrupted uncompressed size field
// can never drive a large allocation: every variant must fail cheaply.
func TestCorruptMAMHeaderSizes(t *testing.T) {
	orig, err := os.ReadFile(
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win10/CALC.EXE-3FBEF7FD.pf")
	if err != nil {
		t.Fatal(err)
	}
	for _, size := range []uint32{0, 1, 1 << 30, 0x80000000, 0xffffffff, 100} {
		damaged := append([]byte(nil), orig...)
		damaged[4] = byte(size)
		damaged[5] = byte(size >> 8)
		damaged[6] = byte(size >> 16)
		damaged[7] = byte(size >> 24)
		if _, err := parseWithoutPanic(t, bytes.NewReader(damaged)); err == nil {
			t.Errorf("MAM size %d: expected error", size)
		}
	}
}

// TestCorruptSCCADocumentSizes covers the inner FileSize field on an
// uncompressed document.
func TestCorruptSCCADocumentSizes(t *testing.T) {
	orig, err := os.ReadFile(
		"test_data/Prefetch/Prefetch.Test/TestFiles/Win7/PING.EXE-B29F6629.pf")
	if err != nil {
		t.Fatal(err)
	}
	for _, size := range []uint32{0, 1, 0xffffffff, uint32(len(orig)) + 1, uint32(len(orig)) - 1} {
		damaged := append([]byte(nil), orig...)
		damaged[12] = byte(size)
		damaged[13] = byte(size >> 8)
		damaged[14] = byte(size >> 16)
		damaged[15] = byte(size >> 24)
		if _, err := parseWithoutPanic(t, bytes.NewReader(damaged)); err == nil {
			t.Errorf("SCCA size %d: expected error", size)
		}
	}
}
