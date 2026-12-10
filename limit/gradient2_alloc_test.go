package limit

import "testing"

// TestGradient2OnSampleNoAllocs ensures the hot path does not allocate. The feed rate is per request
// so an allocation here would show up as GC pressure on every service using the limiter.
func TestGradient2OnSampleNoAllocs(t *testing.T) {
	l := NewDefaultGradient2Limit("noalloc", NoopLimitLogger{}, nil)
	// Warm up the metric/registry paths and the recovery accelerator branches.
	for i := 0; i < 1000; i++ {
		l.OnSample(int64(i), 1000+int64(i%50), l.EstimatedLimit(), i%97 == 0)
	}
	allocs := testing.AllocsPerRun(1000, func() {
		l.OnSample(1, 1200, 10, false)
	})
	if allocs != 0 {
		t.Fatalf("OnSample allocated %v objects per call, want 0", allocs)
	}
}

// BenchmarkGradient2OnSample is the CPU budget reference for the per request hot path.
func BenchmarkGradient2OnSample(b *testing.B) {
	l := NewDefaultGradient2Limit("bench", NoopLimitLogger{}, nil)
	rtt := int64(1_000_000)
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		l.OnSample(int64(i), rtt, int(l.EstimatedLimit()), false)
	}
}
