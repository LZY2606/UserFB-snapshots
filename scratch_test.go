package cpio

import (
	"bytes"
	"errors"
	"io"
	"math/rand"
	"testing"
)

// regressBuildArchive writes regular files with the given sizes/content using the
// package Writer (newc when checksums are zero, crc otherwise).
func regressBuildArchive(t *testing.T, files []struct {
	name string
	body []byte
	crc  bool
}) []byte {
	t.Helper()
	buf := new(bytes.Buffer)
	w := NewWriter(buf)
	for _, f := range files {
		h := &Header{Name: f.name, Mode: ModeRegular | 0644, Size: int64(len(f.body))}
		if f.crc {
			hh := NewHash()
			hh.Write(f.body)
			h.Checksum = hh.Sum32()
			if h.Checksum == 0 {
				h.Checksum = 1 // writer switches format based on this
			}
		}
		if err := w.WriteHeader(h); err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(f.body); err != nil {
			t.Fatal(err)
		}
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestRegressNoTrailerAndTruncation(t *testing.T) {
	body := bytes.Repeat([]byte("abcdefgh"), 64)
	arc := regressBuildArchive(t, []struct {
		name string
		body []byte
		crc  bool
	}{{"a.txt", body, false}})

	// Strip the TRAILER entry: find its magic.
	idx := bytes.LastIndex(arc, []byte("070701"))
	if idx < 0 {
		t.Fatal("no trailer found")
	}
	noTrailer := arc[:idx]
	r := NewReader(bytes.NewReader(noTrailer))
	for {
		_, err := r.Next()
		if err == nil {
			io.Copy(io.Discard, r)
			continue
		}
		if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("no-trailer: got %v, want unexpected EOF", err)
		}
		break
	}

	// Truncate in the middle of the second file's data.
	arc2 := regressBuildArchive(t, []struct {
		name string
		body []byte
		crc  bool
	}{{"a.txt", body, false}, {"b.txt", body, false}})
	cut := bytes.Index(arc2, []byte("b.txt")) + len("b.txt") + 10
	r = NewReader(bytes.NewReader(arc2[:cut]))
	var err error
	for err == nil {
		var h *Header
		h, err = r.Next()
		if err == nil && h.Name == "b.txt" {
			_, err = io.Copy(io.Discard, r)
		}
	}
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("truncated: got %v, want unexpected EOF", err)
	}
}

// TestChecksumErrorTiming checks that a checksum mismatch is reported whether
// the caller reads everything, reads a little, or reads nothing at all, and
// always before the following entry is returned.
func TestRegressChecksumErrorTiming(t *testing.T) {
	body := bytes.Repeat([]byte("x"), 100)
	arc := regressBuildArchive(t, []struct {
		name string
		body []byte
		crc  bool
	}{{"bad.bin", body, true}, {"after.bin", []byte("after"), false}})
	// Flip a data byte in the first entry.
	pos := bytes.Index(arc, body)
	arc[pos] ^= 0xff

	cases := []struct {
		name  string
		readN int
	}{
		{"read-all", len(body)},
		{"read-some", 7},
		{"read-none", 0},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			r := NewReader(bytes.NewReader(arc))
			h, err := r.Next()
			if err != nil {
				t.Fatal(err)
			}
			if h.Name != "bad.bin" {
				t.Fatalf("name = %q", h.Name)
			}
			if tc.readN > 0 {
				buf := make([]byte, tc.readN)
				n, _ := io.ReadFull(r, buf)
				if n == 0 {
					t.Fatal("read nothing")
				}
			}
			var got error
			for got == nil {
				var h2 *Header
				h2, got = r.Next()
				if got == nil && h2.Name == "after.bin" {
					t.Fatalf("returned later entry %q before checksum error", h2.Name)
				}
			}
			if !errors.Is(got, ErrChecksum) {
				t.Fatalf("got %v, want ErrChecksum", got)
			}
		})
	}
}

func TestRegressBadHeaders(t *testing.T) {
	body := []byte("hello world, this is data")
	arc := regressBuildArchive(t, []struct {
		name string
		body []byte
		crc  bool
	}{{"a.txt", body, false}})

	// Mutations that must yield ErrHeader: corrupt a hex field and a name
	// length. Magic is 6 bytes, fields follow.
	bad := func(mut func([]byte) []byte) {
		t.Helper()
		b := mut(append([]byte(nil), arc...))
		r := NewReader(bytes.NewReader(b))
		_, err := r.Next()
		if !errors.Is(err, ErrHeader) {
			t.Fatalf("got %v, want ErrHeader", err)
		}
	}
	// Non-hex digit in mode field (offset 6+14).
	bad(func(b []byte) []byte { b[20] = 'G'; return b })
	// Bad magic.
	bad(func(b []byte) []byte { b[4] = 'X'; return b })
	// Impossible field values must not panic or hang either.
	// namesize = 0xFFFFFFFF (offset 6+94).
	bad(func(b []byte) []byte { copy(b[100:108], []byte("FFFFFFFF")); return b })
	// name without NUL terminator.
	bad(func(b []byte) []byte { b[bytes.Index(b, []byte("a.txt"))+5] = 'X'; return b })

	// odc: non-octal namesize.
	odc := regressBuildODC(t, "a.txt", body)
	r := NewReader(bytes.NewReader(odc))
	if _, err := r.Next(); err != nil {
		t.Fatalf("valid odc: %v", err)
	}
	odcBad := append([]byte(nil), odc...)
	odcBad[6+53] = '8' // namesize field is octal
	r = NewReader(bytes.NewReader(odcBad))
	if _, err := r.Next(); !errors.Is(err, ErrHeader) {
		t.Fatalf("odc bad header: got %v, want ErrHeader", err)
	}
}

func regressBuildODC(t *testing.T, name string, body []byte) []byte {
	t.Helper()
	buf := new(bytes.Buffer)
	buf.Write(odcMagic)
	put := func(s string) { buf.WriteString(s) }
	put("000000")                          // dev
	put("000001")                          // ino
	put("100644")                          // mode
	put("000000")                          // uid
	put("000000")                          // gid
	put("000001")                          // nlink
	put("000000")                          // rdev
	put("00000000000")                     // mtime
	put(regressOctalField(len(name)+1, 6)) // namesize
	put(regressOctalField(0, 11))          // filesize
	buf.WriteString(name)
	buf.WriteByte(0)
	put(regressOctalField(len(body), 11))
	buf.Write(body)
	buf.Write(odcMagic)
	buf.WriteString("TRAILER!!!")
	buf.WriteByte(0)
	return buf.Bytes()
}

func regressOctalField(v, width int) string {
	s := ""
	for v > 0 {
		s = string(rune('0'+v%8)) + s
		v /= 8
	}
	for len(s) < width {
		s = "0" + s
	}
	return s
}

// TestNoPanicOnMutations hammers the reader with random mutations of all three
// formats; it must never panic and must terminate.
func TestRegressNoPanicOnMutations(t *testing.T) {
	body := bytes.Repeat([]byte("abcdefgh"), 40)
	svr4 := regressBuildArchive(t, []struct {
		name string
		body []byte
		crc  bool
	}{{"a.txt", body, false}, {"b.txt", body, true}})
	odc := regressBuildODC(t, "a.txt", body)
	rng := rand.New(rand.NewSource(1))
	for i := 0; i < 5000; i++ {
		src := svr4
		if i%2 == 0 {
			src = odc
		}
		b := append([]byte(nil), src...)
		for j := 0; j < 1+rng.Intn(6); j++ {
			b[rng.Intn(len(b))] = byte(rng.Intn(256))
		}
		if rng.Intn(3) == 0 {
			b = b[:rng.Intn(len(b)+1)]
		}
		func() {
			defer func() {
				if p := recover(); p != nil {
					t.Fatalf("panic on mutation %d: %v", i, p)
				}
			}()
			r := NewReader(bytes.NewReader(b))
			for k := 0; k < 200; k++ {
				_, err := r.Next()
				if err != nil {
					return
				}
				switch rng.Intn(3) {
				case 0:
					io.Copy(io.Discard, r)
				case 1:
					r.Read(make([]byte, 5))
				}
			}
		}()
	}
}
