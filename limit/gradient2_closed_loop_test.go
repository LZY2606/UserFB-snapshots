package limit

import (
	"container/heap"
	"math/rand"
	"testing"
)

type finishEvent struct {
	at     float64
	svc    float64
	inFlgt int
}
type eventQueue []finishEvent

func (q eventQueue) Len() int            { return len(q) }
func (q eventQueue) Less(i, j int) bool  { return q[i].at < q[j].at }
func (q eventQueue) Swap(i, j int)       { q[i], q[j] = q[j], q[i] }
func (q *eventQueue) Push(x interface{}) { *q = append(*q, x.(finishEvent)) }
func (q *eventQueue) Pop() interface{} {
	old := *q
	n := len(old)
	it := old[n-1]
	*q = old[:n-1]
	return it
}

// TestGradient2ClosedLoopThroughput models a downstream with a hard concurrency capacity of 48 that
// degrades gracefully once saturated (each request's service time grows with the number of in flight
// requests). A limiter whose baseline is biased low parks at a tiny limit and leaves most of the
// downstream capacity unused; the criterion is that the limiter still admits enough traffic to reach
// more than half of the downstream capacity.
func TestGradient2ClosedLoopThroughput(t *testing.T) {
	t.Parallel()

	const capacity = 48
	const baseService = 20.0 // ms
	const requests = 200000
	const measureFrom = 60000

	for _, jitter := range []float64{0.0, 0.3} {
		jitter := jitter
		l := NewDefaultGradient2Limit("closed", NoopLimitLogger{}, nil)
		rng := rand.New(rand.NewSource(1))
		var q eventQueue
		heap.Init(&q)
		inFlight := 0
		now := 0.0
		done := 0
		for done < requests {
			for inFlight < l.EstimatedLimit() {
				infl := inFlight + 1
				svc := baseService * float64(infl) / float64(capacity)
				if svc < baseService {
					svc = baseService
				}
				if jitter > 0 {
					svc *= 1 + jitter*rng.NormFloat64()
				}
				heap.Push(&q, finishEvent{at: now + svc, svc: svc, inFlgt: infl})
				inFlight++
			}
			ev := heap.Pop(&q).(finishEvent)
			now = ev.at
			inFlight--
			done++
			l.OnSample(0, int64(ev.svc*1e6), ev.inFlgt, false)
		}
		// Capacity is 48 requests per baseService; measure the achieved rate over the whole run
		// (after warmup the limit is stationary, so total elapsed time is representative).
		achieved := float64(done) / now * baseService / capacity
		if achieved < 0.5 {
			t.Fatalf("throughput is only %.1f%% of the downstream capacity (limit=%d)", achieved*100, l.EstimatedLimit())
		}
		t.Logf("jitter=%.1f throughput=%.1f%% of capacity, final limit=%d", jitter, achieved*100, l.EstimatedLimit())
	}
}
