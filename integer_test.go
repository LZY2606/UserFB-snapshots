package bloom

import (
	"bytes"
	"encoding/gob"
	"encoding/json"
	"math"
	"math/bits"
	"testing"
)

func TestUint64Basic(t *testing.T) {
	f := NewWithEstimates(1000, 0.001)
	for i := uint64(0); i < 1000; i++ {
		if f.TestAndAddUint64(i * 7) {
			if i > 0 && f.TestUint64(i*7) == false {
				t.Fatalf("inconsistent result for %d", i*7)
			}
		}
	}
	for i := uint64(0); i < 1000; i++ {
		if !f.TestUint64(i * 7) {
			t.Fatalf("false negative for %d", i*7)
		}
		if !f.TestLocations(LocationsUint64(i*7, f.K())) {
			t.Fatalf("TestLocations disagrees for %d", i*7)
		}
	}
}

func TestUint64FPP(t *testing.T) {
	n := uint(20000)
	f := NewWithEstimates(n, 0.01)
	for i := uint64(0); i < uint64(n); i++ {
		f.AddUint64(i)
	}
	fp := 0
	rounds := 200000
	for i := 0; i < rounds; i++ {
		if f.TestUint64(uint64(n) + 1 + uint64(i)) {
			fp++
		}
	}
	rate := float64(fp) / float64(rounds)
	if rate > 0.015 {
		t.Errorf("false positive rate too high: %f", rate)
	}
}

func BenchmarkAddUint64(b *testing.B) {
	f := NewWithEstimates(uint(b.N), 0.0001)
	for i := 0; i < b.N; i++ {
		f.AddUint64(uint64(i))
	}
}

func BenchmarkTestUint64(b *testing.B) {
	f := NewWithEstimates(100000, 0.001)
	for i := uint64(0); i < 100000; i++ {
		f.AddUint64(i)
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		f.TestUint64(uint64(i))
	}
}

// BenchmarkUint64Workload models a dedup pipeline: a load of inserts,
// then a mix of lookups and test-and-adds on mostly-absent keys.
func BenchmarkUint64Workload(b *testing.B) {
	n := 100000
	f := NewWithEstimates(uint(n), 0.001)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		for j := 0; j < n; j++ {
			f.AddUint64(uint64(j))
		}
		for j := 0; j < 4*n; j++ {
			f.TestUint64(uint64(n + j))
		}
		for j := 0; j < n; j++ {
			f.TestAndAddUint64(uint64(5*n + j))
		}
	}
}

// uint64KeyShapes are the id shapes seen in production dedup pipelines.
// Each shape maps a sequence number to a key; continuing the sequence
// yields keys that are guaranteed not to have been inserted.
var uint64KeyShapes = []struct {
	name string
	key  func(i uint64) uint64
}{
	{"sequential", func(i uint64) uint64 { return 1 + i }},
	{"stride-4096", func(i uint64) uint64 { return i * 4096 }},
	{"stride-250", func(i uint64) uint64 { return 1733700000000 + i*250 }},
	{"byte-reversed", func(i uint64) uint64 { return bits.ReverseBytes64(i + 1) }},
	{"high-shard", func(i uint64) uint64 { return (i%32)<<56 | (i / 32) }},
	{"snowflake", func(i uint64) uint64 {
		ts := uint64(1733700000000) + i/4096
		return ts<<22 | (uint64(i/4096)%1024)<<12 | i%4096
	}},
	{"negative", func(i uint64) uint64 { return uint64(int64(-1) - int64(i)) }},
	{"random", func(i uint64) uint64 { // splitmix64, deterministic
		x := i + 0x9e3779b97f4a7c15
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9
		x = (x ^ (x >> 27)) * 0x94d049bb133111eb
		return x ^ (x >> 31)
	}},
}

// theoreticalFPRate is the false positive rate of an ideal Bloom filter
// with m bits and k hash functions holding n entries.
func theoreticalFPRate(m, k, n uint) float64 {
	return math.Pow(1-math.Exp(-float64(k)*float64(n)/float64(m)), float64(k))
}

// TestUint64FalsePositiveShapes checks that no common id shape inflates
// the false positive rate beyond 1.25x the theoretical value, for both
// estimated and power-of-two filter sizes.
func TestUint64FalsePositiveShapes(t *testing.T) {
	const n = uint(100000)
	const samples = 400000
	configs := []struct {
		name string
		new  func() *BloomFilter
		m, k uint
	}{
		{"estimates", func() *BloomFilter { return NewWithEstimates(n, 0.001) }, 1437759, 10},
		{"power-of-two", func() *BloomFilter { return New(1<<20, 7) }, 1 << 20, 7},
		{"odd-size", func() *BloomFilter { return New(999983, 5) }, 999983, 5},
	}
	for _, cfg := range configs {
		theory := theoreticalFPRate(cfg.m, cfg.k, n)
		for _, shape := range uint64KeyShapes {
			f := cfg.new()
			if f.Cap() != cfg.m || f.K() != cfg.k {
				t.Fatalf("%s: unexpected filter parameters m=%d k=%d", cfg.name, f.Cap(), f.K())
			}
			for i := uint64(0); i < uint64(n); i++ {
				f.AddUint64(shape.key(i))
			}
			// No false negatives, and locations agree with direct tests.
			for i := uint64(0); i < uint64(n); i++ {
				key := shape.key(i)
				if !f.TestUint64(key) {
					t.Fatalf("%s/%s: false negative for inserted key", cfg.name, shape.name)
				}
				if !f.TestLocations(LocationsUint64(key, f.K())) {
					t.Fatalf("%s/%s: TestLocations disagrees for inserted key", cfg.name, shape.name)
				}
			}
			fp := 0
			for j := uint64(0); j < samples; j++ {
				key := shape.key(uint64(n) + 17 + j)
				if f.TestUint64(key) {
					fp++
				}
				if got, want := f.TestUint64(key), f.TestLocations(LocationsUint64(key, f.K())); got != want {
					t.Fatalf("%s/%s: TestUint64=%v but TestLocations=%v", cfg.name, shape.name, got, want)
				}
			}
			rate := float64(fp) / samples
			if rate > 1.25*theory {
				t.Errorf("%s/%s: false positive rate %f exceeds 1.25x theoretical %f",
					cfg.name, shape.name, rate, theory)
			}
		}
	}
}

// TestUint64Sizes sweeps awkward m and k combinations, verifying that
// inserted keys are always found and that LocationsUint64 stays
// consistent with TestUint64.
func TestUint64Sizes(t *testing.T) {
	ms := []uint{1, 2, 63, 64, 65, 127, 128, 1000, 4096, 1 << 16, (1 << 16) + 1}
	ks := []uint{1, 2, 3, 7, 16}
	for _, m := range ms {
		for _, k := range ks {
			f := New(m, k)
			for i := uint64(0); i < 200; i++ {
				key := uint64(i)*2654435761 + uint64(m)
				f.TestAndAddUint64(key)
			}
			for i := uint64(0); i < 200; i++ {
				key := uint64(i)*2654435761 + uint64(m)
				if !f.TestUint64(key) {
					t.Fatalf("m=%d k=%d: false negative for %d", m, k, key)
				}
				if !f.TestAndAddUint64(key) {
					t.Fatalf("m=%d k=%d: TestAndAddUint64 lost %d", m, k, key)
				}
				if !f.TestLocations(LocationsUint64(key, k)) {
					t.Fatalf("m=%d k=%d: TestLocations disagrees for %d", m, k, key)
				}
			}
		}
	}
}

// TestUint64SlowPath exercises filters whose declared m exceeds the
// bitset length (built with FromWithM), where the integer methods must
// go through the BitSet API, and checks they agree with the fast path.
func TestUint64SlowPath(t *testing.T) {
	const m = 1 << 16
	const k = 5
	fast := New(m, k)
	slow := FromWithM(make([]uint64, 64), m, k) // 4096 bits backing, m = 65536
	if slow.BitSet().Len() >= m {
		t.Fatalf("test setup: expected a short bitset")
	}
	for i := uint64(0); i < 5000; i++ {
		key := uint64(i) * 4096
		fast.AddUint64(key)
		slow.AddUint64(key)
	}
	for i := uint64(0); i < 10000; i++ {
		key := uint64(i) * 4096
		if got, want := slow.TestUint64(key), fast.TestUint64(key); got != want {
			t.Fatalf("slow path TestUint64(%d)=%v, fast path=%v", key, got, want)
		}
		if got, want := slow.TestAndAddUint64(key), fast.TestAndAddUint64(key); got != want {
			t.Fatalf("slow path TestAndAddUint64(%d)=%v, fast path=%v", key, got, want)
		}
		if !slow.TestLocations(LocationsUint64(key, k)) != !slow.TestUint64(key) {
			t.Fatalf("slow path: TestLocations disagrees with TestUint64 for %d", key)
		}
	}
}

// TestUint64ZeroAllocs requires the integer-key operations to perform no
// heap allocations per call.
func TestUint64ZeroAllocs(t *testing.T) {
	f := NewWithEstimates(100000, 0.001)
	for i := uint64(0); i < 100000; i++ {
		f.AddUint64(i)
	}
	allocs := testing.AllocsPerRun(1000, func() {
		f.AddUint64(42)
		f.TestUint64(42)
		f.TestUint64(200000)
		f.TestAndAddUint64(43)
	})
	if allocs != 0 {
		t.Fatalf("integer-key operations allocated %v times per call", allocs)
	}
}

// TestUint64Serialization round-trips integer-keyed filters through the
// binary, JSON and gob encodings, and through Copy, Merge and FromWithM,
// verifying that integer-key lookups keep working afterwards.
func TestUint64Serialization(t *testing.T) {
	newFilter := func(lo, hi uint64) *BloomFilter {
		f := NewWithEstimates(10000, 0.001)
		for i := lo; i < hi; i++ {
			f.AddUint64(i * 4096)
		}
		return f
	}
	check := func(t *testing.T, f *BloomFilter, lo, hi uint64) {
		t.Helper()
		for i := lo; i < hi; i++ {
			if !f.TestUint64(i * 4096) {
				t.Fatalf("false negative for %d after round trip", i*4096)
			}
			if !f.TestLocations(LocationsUint64(i*4096, f.K())) {
				t.Fatalf("TestLocations disagrees for %d after round trip", i*4096)
			}
		}
	}

	f := newFilter(0, 5000)

	// Binary WriteTo/ReadFrom, as another process would.
	var buf bytes.Buffer
	if _, err := f.WriteTo(&buf); err != nil {
		t.Fatal(err)
	}
	g := &BloomFilter{}
	if _, err := g.ReadFrom(&buf); err != nil {
		t.Fatal(err)
	}
	check(t, g, 0, 5000)

	// JSON.
	data, err := json.Marshal(f)
	if err != nil {
		t.Fatal(err)
	}
	h := &BloomFilter{}
	if err := json.Unmarshal(data, h); err != nil {
		t.Fatal(err)
	}
	check(t, h, 0, 5000)

	// Gob.
	var gbuf bytes.Buffer
	if err := gob.NewEncoder(&gbuf).Encode(f); err != nil {
		t.Fatal(err)
	}
	gg := &BloomFilter{}
	if err := gob.NewDecoder(&gbuf).Decode(gg); err != nil {
		t.Fatal(err)
	}
	check(t, gg, 0, 5000)

	// Copy.
	check(t, f.Copy(), 0, 5000)

	// Merge with a disjoint integer-keyed filter.
	other := newFilter(5000, 10000)
	if err := g.Merge(other); err != nil {
		t.Fatal(err)
	}
	check(t, g, 0, 10000)

	// Rebuild from the existing bit array.
	rebuilt := FromWithM(f.BitSet().Clone().Words(), f.Cap(), f.K())
	check(t, rebuilt, 0, 5000)
}
