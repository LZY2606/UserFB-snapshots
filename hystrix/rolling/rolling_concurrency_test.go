package rolling

import (
	"sync"
	"testing"
	"time"
)

// TestConcurrentAddAcrossSecondBoundary hammers a Timing from many
// goroutines while the wall clock crosses a second boundary and verifies
// that every single Add is still accounted for afterwards.
func TestConcurrentAddAcrossSecondBoundary(t *testing.T) {
	r := NewTiming()

	const workers = 32
	const addsPerWorker = 2000

	// Start inside the last 100ms of a second so the writes below are
	// guaranteed to straddle at least one second boundary.
	for deadline := time.Now().Add(2 * time.Second); ; {
		now := time.Now()
		if now.UnixNano()%int64(time.Second) >= int64(900*time.Millisecond) {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("timed out waiting for a second boundary")
		}
		time.Sleep(5 * time.Millisecond)
	}

	start := time.Now()
	var wg sync.WaitGroup
	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < addsPerWorker; i++ {
				r.Add(time.Millisecond)
			}
		}()
	}
	wg.Wait()

	if elapsed := time.Since(start); elapsed > 50*time.Second {
		t.Skipf("writes took %v, no longer inside the read window", elapsed)
	}

	if got, want := len(r.SortedDurations()), workers*addsPerWorker; got != want {
		t.Errorf("SortedDurations() holds %d samples, want %d (lost %d)", got, want, want-got)
	}
	if got := r.Mean(); got != 1 {
		t.Errorf("Mean() = %dms, want 1ms", got)
	}
}

// TestConcurrentNumberIncrement does the same for Number: concurrent
// increments across a second boundary must all be counted.
func TestConcurrentNumberIncrement(t *testing.T) {
	n := NewNumber()

	const workers = 32
	const incrementsPerWorker = 2000

	for deadline := time.Now().Add(2 * time.Second); ; {
		now := time.Now()
		if now.UnixNano()%int64(time.Second) >= int64(900*time.Millisecond) {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("timed out waiting for a second boundary")
		}
		time.Sleep(5 * time.Millisecond)
	}

	var wg sync.WaitGroup
	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < incrementsPerWorker; i++ {
				n.Increment(1)
			}
		}()
	}
	wg.Wait()

	if got, want := n.Sum(time.Now()), float64(workers*incrementsPerWorker); got != want {
		t.Errorf("Sum() = %v, want %v", got, want)
	}
}
