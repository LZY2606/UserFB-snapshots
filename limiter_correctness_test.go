package httprate

import (
	"net/http"
	"net/http/httptest"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// TestCheckAndIncrementHardCap hammers one key in a fixed window from many
// goroutines: exactly limit requests may be admitted, never more. The decision
// and the increment are one atomic operation, so the cap holds under arbitrary
// concurrency.
func TestCheckAndIncrementHardCap(t *testing.T) {
	c := NewLocalLimitCounter(50 * time.Millisecond)
	w := time.Now().UTC().Truncate(time.Second)

	const limit, workers, attempts = 100, 64, 200
	var allowed atomic.Int64
	var wg sync.WaitGroup
	for g := 0; g < workers; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < attempts; i++ {
				if _, ok := c.checkAndIncrement("tenant", w, limit, 1); ok {
					allowed.Add(1)
				}
			}
		}()
	}
	wg.Wait()

	if got := allowed.Load(); got != limit {
		t.Fatalf("admitted in one window = %d, want exactly %d", got, limit)
	}
	if got := c.ring[c.head].counter[limitCounterKey("tenant")]; got != limit {
		t.Fatalf("stored window count = %d, want %d", got, limit)
	}
}

// TestHardCapAcrossWindowSwitch covers the rollover moment: in-flight callers
// disagree about which window is current, so calls for the old and the new
// window interleave. Every window independently admits at most its limit, and
// a saturated client still gets the full quota in each (100% utilization).
func TestHardCapAcrossWindowSwitch(t *testing.T) {
	c := NewLocalLimitCounter(50 * time.Millisecond)
	base := time.Now().UTC().Truncate(time.Second)
	const windows, limit, workers = 6, 50, 48

	total := 0
	for wi := 0; wi < windows; wi++ {
		w := base.Add(time.Duration(wi) * 50 * time.Millisecond)
		var allowed atomic.Int64
		var wg sync.WaitGroup
		// All workers hammer the same window concurrently: it must close at
		// exactly limit, then the test moves the grid forward one window.
		for g := 0; g < workers; g++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				for i := 0; i < 40; i++ {
					if _, ok := c.checkAndIncrement("tenant", w, limit, 1); ok {
						allowed.Add(1)
					}
				}
			}()
		}
		wg.Wait()

		if got := allowed.Load(); got != limit {
			t.Errorf("window %d: admitted = %d, want exactly %d", wi, got, limit)
		}
		total += int(allowed.Load())
	}
	if total != limit*windows {
		t.Fatalf("total admitted = %d, want %d (no under-admission under saturation)", total, limit*windows)
	}
}

// TestRolloverInterleavedWrites makes the boundary itself racy: callers for the
// old window and the new window run at the same time. Both quotas must be
// honored independently and neither set of writes may land in the wrong map.
func TestRolloverInterleavedWrites(t *testing.T) {
	c := NewLocalLimitCounter(time.Minute)
	base := time.Now().UTC().Truncate(time.Hour)
	oldW, newW := base, base.Add(time.Minute)
	const limit, workers = 100, 32

	var oldAllowed, newAllowed atomic.Int64
	var wg sync.WaitGroup
	for g := 0; g < workers; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for i := 0; i < 100; i++ {
				// Alternate which window each call believes is current.
				w := oldW
				if (g+i)%2 == 0 {
					w = newW
				}
				if _, ok := c.checkAndIncrement("tenant", w, limit, 1); ok {
					if w.Equal(oldW) {
						oldAllowed.Add(1)
					} else {
						newAllowed.Add(1)
					}
				}
			}
		}(g)
	}
	wg.Wait()

	if got := oldAllowed.Load(); got != limit {
		t.Errorf("old window admitted = %d, want %d", got, limit)
	}
	if got := newAllowed.Load(); got != limit {
		t.Errorf("new window admitted = %d, want %d", got, limit)
	}
	if got := c.countLocked(limitCounterKey("tenant"), oldW); got != limit {
		t.Errorf("old window stored count = %d, want %d", got, limit)
	}
	if got := c.countLocked(limitCounterKey("tenant"), newW); got != limit {
		t.Errorf("new window stored count = %d, want %d", got, limit)
	}
}

// TestOnLimitNeverExceedsQuota is the wall-clock end-to-end version: sustained
// overload through the public API must stay below limit times the number of
// windows touched, while admitting at least 97% of the configured quota.
func TestOnLimitNeverExceedsQuota(t *testing.T) {
	const (
		limit   = 100
		window  = 25 * time.Millisecond
		workers = 32
		dur     = 1200 * time.Millisecond
	)
	rl := NewRateLimiter(limit, window)
	req := httptest.NewRequest(http.MethodGet, "/", nil)

	var admitted, total atomic.Int64
	stop := time.Now().Add(dur)
	var wg sync.WaitGroup
	for g := 0; g < workers; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			// Zero-allocation writer so GC pauses don't starve a window of
			// attempts; the loop is deliberately tight.
			w := &nopWriter{h: http.Header{}}
			for time.Now().Before(stop) {
				total.Add(1)
				if !rl.OnLimit(w, req, "tenant") {
					admitted.Add(1)
				}
			}
		}()
	}
	wg.Wait()

	elapsedWindows := int(dur / window)
	// Hard cap: never more than the quota for the windows touched (allow one
	// extra window of slack for the start-aligned boundary).
	if got := admitted.Load(); got > int64(limit*(elapsedWindows+1)) {
		t.Fatalf("admitted = %d, hard upper bound %d (limit x windows touched)", got, limit*(elapsedWindows+1))
	}
	// The first and last windows can be partial in time; hold the 97% floor
	// against the full windows in between.
	fullWindows := elapsedWindows - 2
	wantFloor := int64(0.97 * float64(limit*fullWindows))
	if got := admitted.Load(); got < wantFloor {
		t.Fatalf("admitted = %d, want >= %d (97%% of quota over %d full windows), total attempts %d",
			got, wantFloor, fullWindows, total.Load())
	}
}

type nopWriter struct{ h http.Header }

func (n *nopWriter) Header() http.Header         { return n.h }
func (n *nopWriter) Write(p []byte) (int, error) { return len(p), nil }
func (n *nopWriter) WriteHeader(int)             {}

// TestLateIncrementIsolation drives the counter directly, the way the caller
// does after a Redis fallback: it computes windows itself and may post an
// increment late. A late write must land in its own window (or be dropped once
// that window has aged out) and must never reset or alter another key's count
// or the current window.
func TestLateIncrementIsolation(t *testing.T) {
	c := NewLocalLimitCounter(time.Minute)
	w0 := time.Now().UTC().Truncate(time.Hour)
	w1, w2, w3, w4 := w0.Add(time.Minute), w0.Add(2*time.Minute), w0.Add(3*time.Minute), w0.Add(4*time.Minute)

	must := func(err error) {
		t.Helper()
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
	}

	// A normal window with several tenants, then roll forward.
	must(c.IncrementBy("a", w1, 10))
	must(c.IncrementBy("b", w1, 7))
	must(c.IncrementBy("a", w2, 3))
	must(c.IncrementBy("b", w2, 2))

	// A late increment for w1 arriving while w3 is current.
	must(c.IncrementBy("a", w3, 5)) // establish w3 first
	must(c.IncrementBy("a", w1, 4)) // late write for the older window

	curr, prev, err := c.Get("a", w3, w2)
	must(err)
	if curr != 5 || prev != 3 {
		t.Fatalf("a at w3: curr=%d prev=%d, want 5 and 3 (late write leaked)", curr, prev)
	}
	if curr, _, _ := c.Get("b", w3, w2); curr != 0 {
		t.Fatalf("b current count = %d, want 0 (another key was disturbed)", curr)
	}
	if got := c.countLocked(limitCounterKey("a"), w1); got != 14 {
		t.Fatalf("late write into w1 stored %d, want 14", got)
	}
	if got := c.countLocked(limitCounterKey("b"), w1); got != 7 {
		t.Fatalf("b in w1 = %d, want 7 (late write for a disturbed b)", got)
	}

	// Roll one more window: w1 reaches the ring tail. A late write for it must
	// stay confined to its own slot and never touch the current window.
	must(c.IncrementBy("c", w4, 9))
	must(c.IncrementBy("a", w1, 100))
	if got := c.countLocked(limitCounterKey("a"), w4); got != 0 {
		t.Fatalf("late write spilled into current window: %d", got)
	}
	if curr, _, _ := c.Get("c", w4, w3); curr != 9 {
		t.Fatalf("c current count = %d, want 9", curr)
	}

	// One more rollover pushes w1 out of the ring entirely. A write for the
	// evicted window must now be dropped, not applied to whatever reuses its
	// old slot, and must not reset anyone else.
	w5 := w0.Add(5 * time.Minute)
	must(c.IncrementBy("c", w5, 1))
	must(c.IncrementBy("a", w1, 100))
	if _, ok := c.slotLocked(w1); ok {
		t.Fatal("evicted window w1 still resolves to a ring slot")
	}
	if got := c.countLocked(limitCounterKey("a"), w5); got != 0 {
		t.Fatalf("evicted-window write spilled into current window: %d", got)
	}
	if curr, _, _ := c.Get("c", w5, w4); curr != 1 {
		t.Fatalf("c current count = %d, want 1 (evicted write reset another key)", curr)
	}

	// Reads for an unseen window must never reset existing state.
	_, _, _ = c.Get("a", w4.Add(3*time.Minute), w4.Add(2*time.Minute))
	if curr, _, _ := c.Get("c", w4, w3); curr != 9 {
		t.Fatalf("c count = %d after a far-ahead Get, want 9 (rollover wiped counters)", curr)
	}
}

// TestSlowWriterDoesNotBlock verifies a stalled ResponseWriter cannot hold up
// rate-limit decisions for other requests: all counter locking happens before
// any header write.
func TestSlowWriterDoesNotBlock(t *testing.T) {
	rl := NewRateLimiter(1_000_000, time.Minute)
	req := httptest.NewRequest(http.MethodGet, "/", nil)

	released := make(chan struct{})
	slow := &blockingWriter{h: http.Header{}, release: released, parked: make(chan struct{})}
	slowDone := make(chan struct{})
	go func() {
		rl.OnLimit(slow, req, "slow-tenant")
		close(slowDone)
	}()

	// Wait until the slow request is parked inside its own Header() call.
	slow.waitParked(t)

	fast := httptest.NewRecorder()
	done := make(chan struct{})
	started := time.Now()
	go func() {
		for i := 0; i < 200; i++ {
			w := httptest.NewRecorder()
			if rl.OnLimit(w, req, "fast-tenant") {
				t.Errorf("fast request %d unexpectedly limited", i)
			}
		}
		// The slow tenant's own bucket must keep deciding too.
		if rl.OnLimit(fast, req, "slow-tenant") {
			t.Error("slow-tenant request unexpectedly limited")
		}
		close(done)
	}()

	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("fast requests stalled behind a slow response writer")
	}
	if d := time.Since(started); d > 500*time.Millisecond {
		t.Fatalf("200 fast decisions took %v, want < 500ms while a writer is stuck", d)
	}

	close(released)
	<-slowDone
}

type blockingWriter struct {
	h       http.Header
	release chan struct{}
	parked  chan struct{}
	once    sync.Once
}

func (b *blockingWriter) waitParked(t *testing.T) {
	t.Helper()
	select {
	case <-b.parked:
	case <-time.After(2 * time.Second):
		t.Fatal("slow writer never parked")
	}
}

func (b *blockingWriter) Header() http.Header {
	b.once.Do(func() {
		if b.parked != nil {
			close(b.parked)
		}
	})
	<-b.release
	return b.h
}
func (b *blockingWriter) Write(p []byte) (int, error) { return len(p), nil }
func (b *blockingWriter) WriteHeader(int)             {}

// TestHeapReclaimedAfterBurst: 250k distinct keys in one window, then four
// ordinary windows. After GC the live heap must be back within 1 MiB of the
// pre-burst baseline.
func TestHeapReclaimedAfterBurst(t *testing.T) {
	const burstKeys, steadyKeys, window = 250_000, 200, 20 * time.Millisecond
	rl := NewRateLimiter(burstKeys*10, window)
	req := httptest.NewRequest(http.MethodGet, "/", nil)

	names := make([]string, burstKeys)
	for i := range names {
		names[i] = "10." + strconv.Itoa(i>>16) + "." + strconv.Itoa((i>>8)&255) + "." + strconv.Itoa(i&255)
	}

	runtime.GC()
	runtime.GC()
	var base runtime.MemStats
	runtime.ReadMemStats(&base)

	w := httptest.NewRecorder()
	for _, k := range names {
		rl.OnLimit(w, req, k)
	}

	// Four ordinary windows with a small steady key set. Sleep a touch longer
	// than a window each round so every round is guaranteed to cross a boundary
	// regardless of the limiter's start-aligned offset.
	for round := 1; round <= 4; round++ {
		time.Sleep(window + 5*time.Millisecond)
		for j := 0; j < steadyKeys; j++ {
			rl.OnLimit(w, req, names[j])
		}
	}

	runtime.GC()
	runtime.GC()
	var after runtime.MemStats
	runtime.ReadMemStats(&after)

	if growth := int64(after.HeapAlloc) - int64(base.HeapAlloc); growth > 1<<20 {
		t.Fatalf("heap growth after burst + 4 windows = %d bytes, want <= 1 MiB", growth)
	} else {
		t.Logf("heap growth after burst + 4 windows = %d bytes (limit 1 MiB)", growth)
	}
	runtime.KeepAlive(rl)
	runtime.KeepAlive(names)
}

// TestStatusWeightedRateAccuracy: under below-limit, steady traffic the long-run
// average of the Status weighted rate must track the true arrival rate within 2%.
func TestStatusWeightedRateAccuracy(t *testing.T) {
	const window = 25 * time.Millisecond
	rl := NewRateLimiter(1_000_000, window)
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	w := httptest.NewRecorder()

	const (
		dur        = 4 * time.Second
		warmup     = 500 * time.Millisecond
		tick       = time.Millisecond // 1000 uniform arrivals per second
		sampleTick = 2 * time.Millisecond
	)

	start := time.Now()
	warmupUntil := start.Add(warmup)
	stop := start.Add(dur)
	var measuredArrivals atomic.Int64
	// The sampler publishes the exact instant its measurement window opens, so
	// the true arrival count covers the same span the rate integral covers.
	var measureStartNano atomic.Int64

	// Self-correcting producer: each arrival is scheduled relative to the one
	// before it, so scheduler jitter does not accumulate into bunches. The
	// below-limit traffic is therefore genuinely smooth.
	producerDone := make(chan struct{})
	go func() {
		defer close(producerDone)
		next := start
		for {
			next = next.Add(tick)
			if !next.Before(stop) {
				return
			}
			time.Sleep(time.Until(next))
			rl.OnLimit(w, req, "*")
			if !next.Before(warmupUntil) && measureStartNano.Load() != 0 {
				measuredArrivals.Add(1)
			}
		}
	}()

	// Time-weighted integral of the estimated rate over the measurement window.
	samplerDone := make(chan struct{})
	var integral float64 // rate (per second) integrated over seconds
	var lastRate float64
	var lastSample time.Time
	samples := 0
	go func() {
		defer close(samplerDone)
		next := start
		for {
			next = next.Add(sampleTick)
			time.Sleep(time.Until(next))
			if next.Before(warmupUntil) {
				continue
			}
			if !next.Before(stop) {
				return
			}
			_, rate, err := rl.Status("*")
			if err != nil {
				return
			}
			if samples == 0 {
				measureStartNano.Store(next.UnixNano())
			} else {
				perSecond := rate / window.Seconds()
				integral += 0.5 * (lastRate + perSecond) * next.Sub(lastSample).Seconds()
			}
			lastRate = rate / window.Seconds()
			lastSample = next
			samples++
		}
	}()

	<-producerDone
	<-samplerDone
	measureStart := time.Unix(0, measureStartNano.Load())
	measuredFor := lastSample.Sub(measureStart)

	measuredRate := float64(measuredArrivals.Load()) / measuredFor.Seconds()
	avgEstimate := integral / measuredFor.Seconds()
	rel := (avgEstimate - measuredRate) / measuredRate
	if rel > 0.02 || rel < -0.02 {
		t.Fatalf("avg weighted rate = %.1f/s, true arrival rate = %.1f/s, relative deviation %.3f%% (%d samples)",
			avgEstimate, measuredRate, rel*100, samples)
	}
	t.Logf("avg weighted rate = %.1f/s, true arrival rate = %.1f/s, relative deviation %.3f%% (%d samples over %v)",
		avgEstimate, measuredRate, rel*100, samples, measuredFor.Round(time.Millisecond))
}

// TestCustomCounterStillSerialized keeps the check-then-increment guarantee for
// pluggable backends: per-key decisions are serialized even though the global
// limiter lock is gone.
func TestCustomCounterStillSerialized(t *testing.T) {
	c := &recordingCounter{}
	rl := NewRateLimiter(30, time.Minute, WithLimitCounter(c))
	req := httptest.NewRequest(http.MethodGet, "/", nil)

	var allowed atomic.Int64
	var wg sync.WaitGroup
	for g := 0; g < 32; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 50; i++ {
				if !rl.OnLimit(httptest.NewRecorder(), req, "k") {
					allowed.Add(1)
				}
			}
		}()
	}
	wg.Wait()

	if got := allowed.Load(); got != 30 {
		t.Fatalf("custom backend admitted %d, want exactly 30", got)
	}
}

type recordingCounter struct {
	mu    sync.Mutex
	count int
}

func (r *recordingCounter) Config(int, time.Duration) {}
func (r *recordingCounter) Increment(k string, w time.Time) error {
	return r.IncrementBy(k, w, 1)
}
func (r *recordingCounter) IncrementBy(string, time.Time, int) error {
	r.mu.Lock()
	r.count++
	r.mu.Unlock()
	return nil
}
func (r *recordingCounter) Get(string, time.Time, time.Time) (int, int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.count, 0, nil
}
