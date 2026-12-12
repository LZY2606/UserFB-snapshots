package id3v2

import (
	"bytes"
	"runtime"
	"testing"
)

func TestAllocMeasurement(t *testing.T) {
	for _, path := range []string{"testdata/field/report-01.mp3", mp3Path} {
		data := mustReadFile(path)
		// Warm pools first.
		tag, err := ParseReader(bytes.NewReader(data), parseOpts)
		if err != nil {
			t.Fatal(err)
		}
		runtime.KeepAlive(tag)

		var a, b runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&a)
		tag, err = ParseReader(bytes.NewReader(data), parseOpts)
		runtime.ReadMemStats(&b)
		if err != nil {
			t.Fatal(err)
		}
		ratio := float64(b.TotalAlloc-a.TotalAlloc) / float64(len(data))
		t.Logf("warm %s: filesize=%d allocs=%d ratio=%.3fx", path, len(data), b.TotalAlloc-a.TotalAlloc, ratio)
		runtime.KeepAlive(tag)
	}
}

// TestAllocMeasurementCold measures a single, first parse with no pool
// warming, the most conservative reading of "parse once".
func TestAllocMeasurementCold(t *testing.T) {
	for _, path := range []string{"testdata/field/report-01.mp3", mp3Path} {
		data := mustReadFile(path)
		var a, b runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&a)
		tag, err := ParseReader(bytes.NewReader(data), parseOpts)
		runtime.ReadMemStats(&b)
		if err != nil {
			t.Fatal(err)
		}
		ratio := float64(b.TotalAlloc-a.TotalAlloc) / float64(len(data))
		t.Logf("cold %s: filesize=%d allocs=%d ratio=%.3fx", path, len(data), b.TotalAlloc-a.TotalAlloc, ratio)
		if ratio > 1.35 {
			t.Fatalf("cold parse allocated %.3fx file size, want <= 1.35x", ratio)
		}
		runtime.KeepAlive(tag)
	}
}
