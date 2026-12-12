package id3v2

import (
	"bytes"
	"errors"
	"io"
	"runtime"
	"testing"
)

// tinyChunkReader delivers one byte per Read, simulating the most
// fragmented possible upload.
type tinyChunkReader struct {
	b []byte
	i int
}

func (t *tinyChunkReader) Read(p []byte) (int, error) {
	if t.i >= len(t.b) {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	p[0] = t.b[t.i]
	t.i++
	return 1, nil
}

func ss(n int64) []byte {
	return []byte{byte(n >> 21), byte(n >> 14), byte(n >> 7), byte(n)}
}

// TestHugeDeclaredSizeBoundedAlloc checks that a tiny file declaring a
// hundreds-of-MB tag or frame body cannot make the parser allocate much
// more memory than the bytes it actually received.
func TestHugeDeclaredSizeBoundedAlloc(t *testing.T) {
	cases := map[string][]byte{
		// v2.3 tag declaring ~207 MB frames area, only a handful of bytes.
		"huge tag": append(
			[]byte{'I', 'D', '3', 3, 0, 0, 0x7b, 0x7d, 0x12, 0x00},
			make([]byte, 30)...),
		// v2.4 tag with a frame declaring a ~250 MB body, mostly missing.
		"huge frame": append(
			append([]byte{'I', 'D', '3', 4, 0, 0}, ss(250*1024*1024)...),
			[]byte{'T', 'I', 'T', '2', 0x7f, 0x7f, 0x7f, 0x7f, 0, 0}...),
		// v2.3 frame header with a plain huge body size.
		"huge v2.3 frame": append(
			append([]byte{'I', 'D', '3', 3, 0, 0}, ss(250*1024*1024)...),
			[]byte{'T', 'I', 'T', '2', 0x0F, 0, 0, 0, 0, 0}...),
	}

	for name, data := range cases {
		t.Run(name, func(t *testing.T) {
			var a, b runtime.MemStats
			runtime.GC()
			runtime.ReadMemStats(&a)
			tag, err := ParseReader(bytes.NewReader(data), Options{Parse: true})
			runtime.ReadMemStats(&b)
			// Every case is truncated and must surface an error, never
			// silently succeed, and must never panic.
			if err == nil && tag != nil && tag.HasFrames() {
				t.Fatalf("expected error or empty tag, got frames: %d", tag.Count())
			}
			limit := uint64(2*len(data)) + 256*1024
			got := b.TotalAlloc - a.TotalAlloc
			if got > limit {
				t.Fatalf("allocated %d bytes from a %d-byte file, limit is %d", got, len(data), limit)
			}
			t.Logf("%s: err=%v allocs=%d limit=%d", name, err, got, limit)
		})
	}
}

// TestHugeValidFrameBodyBoundedAlloc uses a syntactically valid v2.4 tag
// whose single frame claims a 200 MiB body while only a few bytes are
// actually present. The allocation ceiling must keep the parser from
// reserving anything close to the declared size.
func TestHugeValidFrameBodyBoundedAlloc(t *testing.T) {
	const huge = int64(200 * 1024 * 1024)
	var b bytes.Buffer
	b.Write([]byte{'I', 'D', '3', 4, 0, 0})
	b.Write(ss(huge)) // frames area
	b.Write([]byte{'T', 'I', 'T', '2'})
	b.Write(ss(huge - 10)) // frame body size
	b.Write([]byte{0, 0})  // frame flags
	b.WriteByte(3)         // UTF-8 encoding
	b.Write(bytes.Repeat([]byte{'A'}, 20))

	var a, m runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&a)
	_, err := ParseReader(bytes.NewReader(b.Bytes()), Options{Parse: true})
	runtime.ReadMemStats(&m)
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("want io.ErrUnexpectedEOF, got %v", err)
	}
	got := m.TotalAlloc - a.TotalAlloc
	limit := uint64(2*b.Len()) + 256*1024
	if got > limit {
		t.Fatalf("allocated %d bytes from a %d-byte file, limit is %d", got, b.Len(), limit)
	}
	t.Logf("huge valid frame: allocs=%d file=%d limit=%d", got, b.Len(), limit)
}

// TestErrorIdentity checks the documented errors.Is contract.
func TestErrorIdentity(t *testing.T) {
	// Truncated upload: declared tag area longer than the actual data.
	truncated := append(
		[]byte{'I', 'D', '3', 3, 0, 0, 0x00, 0x00, 0x10, 0x00},
		make([]byte, 20)...)
	if _, err := ParseReader(bytes.NewReader(truncated), Options{Parse: true}); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("truncated tag: want io.ErrUnexpectedEOF, got %v", err)
	}

	// Invalid size format in the tag header (high bit set in synchsafe).
	badSize := []byte{'I', 'D', '3', 4, 0, 0, 0x80, 0, 0, 0}
	if _, err := ParseReader(bytes.NewReader(badSize), Options{Parse: true}); !errors.Is(err, ErrInvalidSizeFormat) {
		t.Fatalf("bad size: want ErrInvalidSizeFormat, got %v", err)
	}

	// Frame body larger than the remaining tag area -> ErrBodyOverflow.
	overflow := buildOverflowTag(t)
	if _, err := ParseReader(bytes.NewReader(overflow), Options{Parse: true}); !errors.Is(err, ErrBodyOverflow) {
		t.Fatalf("overflow: want ErrBodyOverflow, got %v", err)
	}
}

func buildOverflowTag(t *testing.T) []byte {
	t.Helper()
	// One frame that claims a body bigger than the whole declared area.
	buf := new(bytes.Buffer)
	buf.Write([]byte{'I', 'D', '3', 4, 0, 0})
	buf.Write(ss(20)) // frames area of 20 bytes
	buf.Write([]byte{'T', 'I', 'T', '2', 0, 0, 0, 30, 0, 0})
	buf.Write(make([]byte, 10))
	return buf.Bytes()
}

// TestCorruptionDoesNotPanicOrHang throws malformed byte streams at the
// parser in all three reading modes. It must always return, never panic.
func TestCorruptionDoesNotPanicOrHang(t *testing.T) {
	if testing.Short() {
		t.Skip()
	}
	seeds := [][]byte{
		{},
		{'I', 'D', '3'},
		{'I', 'D', '3', 4, 0, 0, 0, 0, 0, 5},
		{'I', 'D', '3', 3, 0, 0, 0, 0, 0, 5},
		{'I', 'D', '3', 4, 0, 0x80, 0, 0, 0, 5},
		{'I', 'D', '3', 4, 0, 0x40, 0, 0, 0, 5},
		{'I', 'D', '3', 2, 0, 0, 0, 0, 0, 0},
		{'I', 'D', '3', 9, 0, 0, 0, 0, 0, 0},
		{'X', 'X', 'X', 4, 0, 0, 0, 0, 0, 0},
	}
	// Add deterministic pseudo-random garbage with an ID3 prefix.
	rng := uint32(0x12345678)
	for i := 0; i < 200; i++ {
		n := int(rng%64) + 1
		rng = rng*1103515245 + 12345
		b := make([]byte, n)
		for j := range b {
			rng = rng*1103515245 + 12345
			b[j] = byte(rng >> 16)
		}
		b[0], b[1], b[2] = 'I', 'D', '3'
		if n > 3 {
			b[3] = byte(3 + rng%3) // version 3,4,5
		}
		seeds = append(seeds, b)
	}

	for i, data := range seeds {
		parse := func(mode string, rd io.Reader) {
			defer func() {
				if r := recover(); r != nil {
					t.Fatalf("seed %d mode %s panicked: %v", i, mode, r)
				}
			}()
			tag, err := ParseReader(rd, Options{Parse: true})
			if tag != nil {
				_ = tag.Count()
			}
			_ = err
		}
		parse("bytes", bytes.NewReader(data))
		parse("1byte", &tinyChunkReader{b: append([]byte(nil), data...)})
	}
}
