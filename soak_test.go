package metrics

import (
	"math/rand"
	"testing"
	"time"
)

// TestDecaySoak replays a few traffic shapes against the decaying sample that
// NewTimer uses and prints what a dashboard would show. It never fails; run it
// with -v to see the numbers.
func TestDecaySoak(t *testing.T) {
	const ms = int64(time.Millisecond)
	r := rand.New(rand.NewSource(7))
	jitter := func() int64 { return r.Int63n(ms / 5) }

	// A service that wants a short memory uses alpha=0.2. Steady 2ms for
	// almost an hour, the backend slows down to 8ms for a minute, then it
	// recovers.
	{
		s := NewExpDecaySample(1028, 0.2).(*ExpDecaySample)
		at := time.Now()
		feed := func(n int, step time.Duration, v int64) {
			for i := 0; i < n; i++ {
				at = at.Add(step)
				s.update(at, v+jitter())
			}
		}
		feed(3500*100, 10*time.Millisecond, 2*ms)
		feed(60*1000, time.Millisecond, 8*ms)
		p := s.Percentiles([]float64{0.5, 0.99})
		t.Logf("alpha=0.2, during the slowdown: p50=%.1fms p99=%.1fms", p[0]/1e6, p[1]/1e6)
		feed(30*1000, time.Millisecond, 2*ms)
		p = s.Percentiles([]float64{0.5, 0.99})
		t.Logf("alpha=0.2, 30s after recovery: p50=%.1fms p99=%.1fms", p[0]/1e6, p[1]/1e6)
	}

	// Friday evening traffic, idle over the night, one slow cold-start request
	// in the morning, then normal traffic again.
	s := NewExpDecaySample(1028, 0.015).(*ExpDecaySample)
	at := time.Now()
	for i := 0; i < 300000; i++ {
		at = at.Add(2 * time.Millisecond)
		s.update(at, 2*ms+jitter())
	}
	at = at.Add(13*time.Hour + 30*time.Minute)
	s.update(at, 9000*ms)
	for i := 0; i < 300000; i++ {
		at = at.Add(2 * time.Millisecond)
		s.update(at, 2*ms+jitter())
	}
	p := s.Percentiles([]float64{0.5, 0.999})
	t.Logf("10 min after the overnight gap: p50=%.1fms p99.9=%.1fms max=%.1fms",
		p[0]/1e6, p[1]/1e6, float64(s.Max())/1e6)
}
