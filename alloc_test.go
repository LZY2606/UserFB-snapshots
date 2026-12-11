package cpio

import (
	"bytes"
	"io"
	"runtime"
	"testing"
)

// regressBigCRC builds a crc archive with n regular entries of size bytes using a
// streaming sink so the test itself does not hold the data.
func regressBigCRC(t testing.TB, n int, size int64, pattern byte) []byte {
	t.Helper()
	buf := new(bytes.Buffer)
	w := NewWriter(buf)
	chunk := make([]byte, 64<<10)
	for i := range chunk {
		chunk[i] = byte(i) ^ pattern
	}
	for i := 0; i < n; i++ {
		h := NewHash()
		for left := size; left > 0; left -= int64(len(chunk)) {
			k := int64(len(chunk))
			if left < k {
				k = left
			}
			h.Write(chunk[:k])
		}
		hdr := &Header{
			Name:     "f.bin",
			Mode:     ModeRegular | 0644,
			Size:     size,
			Checksum: h.Sum32(),
		}
		if hdr.Checksum == 0 {
			hdr.Checksum = 1
		}
		if err := w.WriteHeader(hdr); err != nil {
			t.Fatal(err)
		}
		for left := size; left > 0; left -= int64(len(chunk)) {
			k := int64(len(chunk))
			if left < k {
				k = left
			}
			if _, err := w.Write(chunk[:k]); err != nil {
				t.Fatal(err)
			}
		}
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func regressAllocFor(t *testing.T, f func()) uint64 {
	t.Helper()
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	f()
	runtime.ReadMemStats(&after)
	return after.TotalAlloc - before.TotalAlloc
}

func TestRegressAllocLargeEntries(t *testing.T) {
	const size = 40 << 20
	arc := regressBigCRC(t, 2, size, 7)
	buf := make([]byte, 64<<10)
	modes := []struct {
		name string
		run  func(r *Reader)
	}{
		{"read-all", func(r *Reader) {
			for {
				h, err := r.Next()
				if err != nil {
					if err != io.EOF {
						t.Fatal(err)
					}
					return
				}
				for {
					if _, err := r.Read(buf); err != nil {
						break
					}
				}
				_ = h
			}
		}},
		{"copy-all", func(r *Reader) {
			for {
				if _, err := r.Next(); err != nil {
					if err != io.EOF {
						t.Fatal(err)
					}
					return
				}
				if _, err := io.Copy(io.Discard, r); err != nil {
					t.Fatal(err)
				}
			}
		}},
		{"read-some", func(r *Reader) {
			for {
				if _, err := r.Next(); err != nil {
					if err != io.EOF {
						t.Fatal(err)
					}
					return
				}
				r.Read(buf[:100])
			}
		}},
		{"skip", func(r *Reader) {
			for {
				if _, err := r.Next(); err != nil {
					if err != io.EOF {
						t.Fatal(err)
					}
					return
				}
			}
		}},
	}
	for _, m := range modes {
		t.Run(m.name, func(t *testing.T) {
			got := regressAllocFor(t, func() { m.run(NewReader(bytes.NewReader(arc))) })
			if got > 4<<20 {
				t.Fatalf("%s: allocated %d bytes, want <= %d", m.name, got, 4<<20)
			}
			t.Logf("%s: %d bytes", m.name, got)
		})
	}
}

func TestRegressAllocManySmallEntries(t *testing.T) {
	const n = 3000
	const size = 20 << 10
	arc := regressBigCRC(t, n, size, 3)
	buf := make([]byte, size)
	got := regressAllocFor(t, func() {
		r := NewReader(bytes.NewReader(arc))
		for i := 0; ; i++ {
			_, err := r.Next()
			if err != nil {
				if err != io.EOF {
					t.Fatal(err)
				}
				return
			}
			switch i % 3 {
			case 0:
				io.ReadFull(r, buf)
			case 1:
				r.Read(buf[:17])
			case 2: // skip
			}
		}
	})
	avg := got / n
	if avg > 2048 {
		t.Fatalf("avg %d bytes/entry, want <= 2048 (total %d)", avg, got)
	}
	t.Logf("avg %d bytes/entry (total %d)", avg, got)
}
