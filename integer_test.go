package bloom

import "testing"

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
