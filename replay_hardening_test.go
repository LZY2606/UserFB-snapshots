package brotli

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"runtime"
	"testing"
	"time"
)

func mustHexSeed(s string) []byte {
	b, err := decodeHex(s)
	if err != nil {
		panic(err)
	}
	return b
}

/*
Regression tests for the hardened replay path:

  - Malformed and truncated uploads must surface as errors from Read (the
    decoder's existing brotli error taxonomy, or io.ErrUnexpectedEOF for
    truncation) and must never panic or hang.
  - Small-output-buffer reads of valid streams, including LargeWindow
    streams, must reproduce the original bytes exactly.
  - A bad stream that produces little output must not force a large ring
    allocation: the TotalAlloc delta of one decode is capped at 1 MiB.
*/

func readReplaySample(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile("testdata/replay/" + name)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

// decodeOnce mirrors cmd/brreplay's measurement: a fresh Reader, io.Copy to
// discard, and the runtime.MemStats TotalAlloc delta around the decode.
func decodeOnceMeasured(data []byte, largeWindow bool) (n int64, err error, allocMiB float64) {
	runtime.GC()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)

	r := NewReaderOptions(bytes.NewReader(data), ReaderOptions{LargeWindow: largeWindow})
	n, err = io.Copy(io.Discard, r)

	runtime.ReadMemStats(&m1)
	allocMiB = float64(m1.TotalAlloc-m0.TotalAlloc) / (1 << 20)
	return
}

func TestReplaySamplesReturnErrorsWithoutPanic(t *testing.T) {
	cases := []struct {
		name     string
		wantCode int // negative decoder error code; 0 means io.ErrUnexpectedEOF
		wantEOF  bool
	}{
		// Context-map RLE run overran the map because the repeat bias was
		// added after the bounds check.
		{"upload-0210.br", decoderErrorFormatContextMapRepeat, false},
		// Distance block type could equal the number of block types and was
		// not wrapped, slicing the distance context map to zero length.
		{"upload-0632.br", decoderErrorFormatBlockLength1, false},
		// Truncated while decoding an uncompressed metablock that advertises
		// an ~8 MiB length; the stream ends after 180 output bytes.
		{"upload-0907.br", 0, true},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			data := readReplaySample(t, tc.name)

			type result struct {
				n        int64
				err      error
				alloc    float64
				panicked any
			}
			ch := make(chan result, 1)
			go func() {
				defer func() {
					if p := recover(); p != nil {
						ch <- result{panicked: p}
					}
				}()
				n, err, alloc := decodeOnceMeasured(data, false)
				ch <- result{n: n, err: err, alloc: alloc}
			}()

			var res result
			select {
			case res = <-ch:
			case <-time.After(3 * time.Second):
				t.Fatal("decode did not finish within 3 seconds")
			}

			if res.panicked != nil {
				t.Fatalf("decoder panicked: %v", res.panicked)
			}
			if res.err == nil {
				t.Fatalf("expected an error, got nil (decoded %d bytes)", res.n)
			}

			if tc.wantEOF {
				if !errors.Is(res.err, io.ErrUnexpectedEOF) {
					t.Fatalf("error = %v, want io.ErrUnexpectedEOF", res.err)
				}
			} else {
				var de decodeError
				if !errors.As(res.err, &de) {
					t.Fatalf("error %T %v is not a brotli decodeError", res.err, res.err)
				}
				if int(de) != tc.wantCode {
					t.Fatalf("error code = %d (%s), want %d (%s); full error: %v",
						int(de), decoderErrorString(int(de)),
						tc.wantCode, decoderErrorString(tc.wantCode), res.err)
				}
			}

			if res.alloc > 1.0 {
				t.Fatalf("TotalAlloc delta = %.2f MiB for a low-output bad stream; limit is 1 MiB", res.alloc)
			}
			t.Logf("n=%d err=%v alloc=%.3f MiB", res.n, res.err, res.alloc)
		})
	}
}

func decodeWithOutputBuffer(data []byte, largeWindow bool, bufSize int) ([]byte, error) {
	r := NewReaderOptions(bytes.NewReader(data), ReaderOptions{LargeWindow: largeWindow})
	var out bytes.Buffer
	buf := make([]byte, bufSize)
	for {
		n, err := r.Read(buf)
		if n > 0 {
			out.Write(buf[:n])
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				return out.Bytes(), nil
			}
			return out.Bytes(), err
		}
		// A zero-length decoded stream can yield (0, nil) once before the
		// following Read reports io.EOF; keep draining.
	}
}

func compressTestPayload(t *testing.T, payload []byte, quality, lgwin int) []byte {
	t.Helper()
	var b bytes.Buffer
	w := NewWriterOptions(&b, WriterOptions{Quality: quality, LGWin: lgwin})
	if _, err := w.Write(payload); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return b.Bytes()
}

func deterministicTestBytes(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte((i*1103515245 + 12345) >> 16)
	}
	return b
}

func TestChunkedDecodeRoundTrip(t *testing.T) {
	opticks, err := os.ReadFile("testdata/Isaac.Newton-Opticks.txt")
	if err != nil {
		t.Fatal(err)
	}
	payloads := []struct {
		name string
		data []byte
	}{
		{"empty", nil},
		{"one-byte", []byte("A")},
		{"small-text", []byte("hello world!")},
		{"repeated", bytes.Repeat([]byte("the quick brown fox jumps over the lazy dog. "), 500)},
		{"zeros-1MiB", bytes.Repeat([]byte{0}, 1<<20)},
		{"opticks", opticks},
		{"random-128KiB", deterministicTestBytes(128 << 10)},
		{"utf8", []byte("Brotli 解压测试 — 中文内容与 emoji 😀. ")},
	}
	bufSizes := []int{1, 2, 3, 16, 256, 4096}

	for _, p := range payloads {
		for _, quality := range []int{0, 5, 9, 11} {
			for _, lgwin := range []int{16, 22, 24} {
				encoded := compressTestPayload(t, p.data, quality, lgwin)
				for _, bs := range bufSizes {
					got, err := decodeWithOutputBuffer(encoded, false, bs)
					if err != nil {
						t.Fatalf("%s q=%d lgwin=%d buf=%d: decode: %v",
							p.name, quality, lgwin, bs, err)
					}
					if !bytes.Equal(got, p.data) {
						t.Fatalf("%s q=%d lgwin=%d buf=%d: output %d bytes, want %d",
							p.name, quality, lgwin, bs, len(got), len(p.data))
					}
				}
			}
		}
	}
}

func TestLargeWindowChunkedRoundTrip(t *testing.T) {
	// Reference Brotli CLI streams with window bits 25 and 30 (RFC 9841),
	// plus the minimum-size large-window stream.
	streams := []struct {
		hex  string
		want []byte
	}{
		{"1159fd7f047e67821d3bc54a87d99742506f452497204674a990c656043d56216084fc931cf52200",
			bytes.Repeat([]byte("Brotli PDF stream\n"), 4096)},
		{"115efd7f047e67821d3bc54a87d99742506f452497204674a990c656043d56216084fc931cf52200",
			bytes.Repeat([]byte("Brotli PDF stream\n"), 4096)},
		{"110a22000242726f746c69205044462073747265616d0a03",
			[]byte("Brotli PDF stream\n")},
	}
	for _, s := range streams {
		data := mustHexTest(t, s.hex)
		for _, bs := range []int{1, 3, 7, 4096} {
			got, err := decodeWithOutputBuffer(data, true, bs)
			if err != nil {
				t.Fatalf("lw stream buf=%d: %v", bs, err)
			}
			if !bytes.Equal(got, s.want) {
				t.Fatalf("lw stream buf=%d: got %d bytes, want %d", bs, len(got), len(s.want))
			}
		}
		// LargeWindow disabled must reject the extension header.
		if _, err := decodeWithOutputBuffer(data, false, 4096); err == nil {
			t.Fatal("ordinary reader accepted a LargeWindow stream")
		}
	}
}

func mustHexTest(t *testing.T, s string) []byte {
	t.Helper()
	b, err := decodeHex(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func decodeHex(s string) ([]byte, error) {
	if len(s)%2 != 0 {
		return nil, errors.New("odd hex length")
	}
	b := make([]byte, len(s)/2)
	for i := range b {
		var v byte
		for _, c := range s[2*i : 2*i+2] {
			v <<= 4
			switch {
			case c >= '0' && c <= '9':
				v |= byte(c - '0')
			case c >= 'a' && c <= 'f':
				v |= byte(c-'a') + 10
			default:
				return nil, fmt.Errorf("bad hex char %q", c)
			}
		}
		b[i] = v
	}
	return b, nil
}

// FuzzReplayDecode hammers the decoder with mutated replay samples and
// random input. A panic or hang (the fuzz engine enforces per-input limits)
// fails the fuzz target; errors are expected and ignored.
func FuzzReplayDecode(f *testing.F) {
	for _, name := range []string{"upload-0210.br", "upload-0632.br", "upload-0907.br"} {
		if data, err := os.ReadFile("testdata/replay/" + name); err == nil {
			f.Add(data)
		}
	}
	f.Add(mustHexSeed("1159fd7f047e67821d3bc54a87d99742506f452497204674a990c656043d56216084fc931cf52200"))

	f.Fuzz(func(t *testing.T, data []byte) {
		for _, largeWindow := range []bool{false, true} {
			_, _ = io.Copy(io.Discard, NewReaderOptions(bytes.NewReader(data), ReaderOptions{LargeWindow: largeWindow}))

			r := NewReaderOptions(bytes.NewReader(data), ReaderOptions{LargeWindow: largeWindow})
			buf := make([]byte, 5)
			for {
				n, err := r.Read(buf)
				if err != nil {
					break
				}
				if n == 0 {
					break
				}
			}
		}
	})
}
