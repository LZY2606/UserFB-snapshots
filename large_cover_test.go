package id3v2

import (
	"bytes"
	"runtime"
	"testing"
)

// TestLargeCoverAlloc builds a tag whose picture is bigger than the
// exact-allocation ceiling and checks the parse still stays well under the
// 1.35x heap budget, while a truncated copy stays bounded.
func TestLargeCoverAlloc(t *testing.T) {
	for _, picLen := range []int{5 << 20, 12 << 20} {
		tag := NewEmptyTag()
		tag.SetTitle("Title")
		tag.AddAttachedPicture(PictureFrame{
			Encoding:    EncodingUTF8,
			MimeType:    "image/jpeg",
			PictureType: PTFrontCover,
			Description: "big",
			Picture:     make([]byte, picLen),
		})
		var buf bytes.Buffer
		if _, err := tag.WriteTo(&buf); err != nil {
			t.Fatal(err)
		}
		data := buf.Bytes()

		var a, b runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&a)
		parsed, err := ParseReader(bytes.NewReader(data), parseOpts)
		runtime.ReadMemStats(&b)
		if err != nil {
			t.Fatal(err)
		}
		ratio := float64(b.TotalAlloc-a.TotalAlloc) / float64(len(data))
		t.Logf("pic=%d file=%d ratio=%.3fx", picLen, len(data), ratio)
		if ratio > 1.35 {
			t.Fatalf("large cover parse allocated %.3fx file size, want <= 1.35x", ratio)
		}
		if got := len(parsed.GetFrames("APIC")[0].(PictureFrame).Picture); got != picLen {
			t.Fatalf("picture length mismatch: %d != %d", got, picLen)
		}

		// Truncate the same tag halfway: it must error cheaply.
		truncated := data[:len(data)/2]
		runtime.GC()
		runtime.ReadMemStats(&a)
		_, err = ParseReader(bytes.NewReader(truncated), parseOpts)
		runtime.ReadMemStats(&b)
		if err == nil {
			t.Fatal("expected error from truncated large tag")
		}
		got := b.TotalAlloc - a.TotalAlloc
		limit := uint64(2*len(truncated)) + 256*1024
		if got > limit {
			t.Fatalf("truncated parse allocated %d, limit %d", got, limit)
		}
	}
}
