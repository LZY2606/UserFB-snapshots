package httprate

import (
	"errors"
	"sync"
	"testing"
	"time"
)

// TestLocalCounterReservations exercises the reservation lifecycle directly
// against the counter with explicit window boundaries (no wall clock involved),
// including refunds, overruns, duplicate and cancelled settlements.
func TestLocalCounterReservations(t *testing.T) {
	const window = time.Minute
	c := NewLocalLimitCounter(window)

	w0 := time.Unix(1000, 0).UTC().Truncate(window)
	const key = "k"
	hkey := limitCounterKey(key)

	// An estimate is charged immediately and counts toward admission.
	id, err := c.Reserve(key, w0, 4)
	if err != nil {
		t.Fatalf("Reserve: %v", err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 4 {
		t.Fatalf("bucket after reserve = %d, want 4", got)
	}

	// A second reservation on the same key stacks in the same window bucket.
	id2, err := c.Reserve(key, w0, 2)
	if err != nil {
		t.Fatalf("Reserve 2: %v", err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 6 {
		t.Fatalf("bucket after second reserve = %d, want 6", got)
	}

	// Settling below the estimate refunds the difference.
	if status, err := c.Settle(id, 1); status != StatusSettled || err != nil {
		t.Fatalf("Settle = %v, %v, want settled, nil", status, err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 3 {
		t.Fatalf("bucket after refund settle = %d, want 3 (6 - 3)", got)
	}

	// A one-shot handle: the second Settle changes nothing and reports why.
	status, err := c.Settle(id, 99)
	if !errors.Is(err, ErrReservationAlreadySettled) || status != StatusSettled {
		t.Fatalf("duplicate Settle = %v, %v, want StatusSettled + ErrReservationAlreadySettled", status, err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 3 {
		t.Fatalf("bucket changed by duplicate settle = %d, want 3", got)
	}

	// Settling above the estimate forms additional occupancy in the window.
	if _, err := c.Settle(id2, 5); err != nil {
		t.Fatalf("Settle overrun: %v", err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 6 {
		t.Fatalf("bucket after overrun settle = %d, want 6 (3 + (5 - 2))", got)
	}

	// Cancel keeps the estimate charged; a later settlement is refused.
	id3, err := c.Reserve(key, w0, 3)
	if err != nil {
		t.Fatalf("Reserve 3: %v", err)
	}
	if status, err := c.Cancel(id3); status != StatusCancelled || err != nil {
		t.Fatalf("Cancel = %v, %v, want cancelled, nil", status, err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 9 {
		t.Fatalf("bucket after cancel = %d, want 9 (estimate retained)", got)
	}
	if status, err := c.Settle(id3, 0); !errors.Is(err, ErrReservationCancelled) || status != StatusCancelled {
		t.Fatalf("Settle after cancel = %v, %v, want StatusCancelled + ErrReservationCancelled", status, err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 9 {
		t.Fatalf("bucket changed by post-cancel settle = %d, want 9", got)
	}
	if _, err := c.Cancel(id3); !errors.Is(err, ErrReservationCancelled) {
		t.Fatalf("duplicate Cancel err = %v, want ErrReservationCancelled", err)
	}

	// Unknown handles are reported explicitly.
	if status, err := c.Settle("does-not-exist", 1); !errors.Is(err, ErrReservationNotFound) || status != StatusUnknown {
		t.Fatalf("unknown Settle = %v, %v, want StatusUnknown + ErrReservationNotFound", status, err)
	}
	if status, err := c.Cancel("does-not-exist"); !errors.Is(err, ErrReservationNotFound) || status != StatusUnknown {
		t.Fatalf("unknown Cancel = %v, %v, want StatusUnknown + ErrReservationNotFound", status, err)
	}

	// Negative costs are rejected up front.
	if _, err := c.Reserve(key, w0, -1); !errors.Is(err, ErrInvalidCost) {
		t.Fatalf("negative reserve err = %v, want ErrInvalidCost", err)
	}
	if _, err := c.Settle(id, -1); !errors.Is(err, ErrInvalidCost) {
		t.Fatalf("negative settle err = %v, want ErrInvalidCost", err)
	}

	// Sanity: the raw maps reflect exactly what Get reported.
	if c.latestCounters[hkey] != 9 {
		t.Fatalf("raw latest bucket = %d, want 9", c.latestCounters[hkey])
	}
}

// TestLocalCounterReservationCrossWindow verifies that a request which returns
// after its window ended settles against the original window, never the new
// one; and that reservations survive exactly one window boundary.
func TestLocalCounterReservationCrossWindow(t *testing.T) {
	const window = time.Minute
	c := NewLocalLimitCounter(window)

	w0 := time.Unix(2000, 0).UTC().Truncate(window)
	w1 := w0.Add(window)
	w2 := w1.Add(window)
	const key = "k"

	id, err := c.Reserve(key, w0, 4)
	if err != nil {
		t.Fatalf("Reserve: %v", err)
	}

	// Activity in the next window must not be touched by the late settlement.
	if err := c.IncrementBy(key, w1, 2); err != nil {
		t.Fatalf("IncrementBy: %v", err)
	}
	curr, prev, err := c.Get(key, w1, w0)
	if err != nil || curr != 2 || prev != 4 {
		t.Fatalf("Get at w1 = curr %d, prev %d, %v, want 2, 4", curr, prev, err)
	}

	// Late settlement adjusts the previous window bucket only.
	if status, err := c.Settle(id, 1); status != StatusSettled || err != nil {
		t.Fatalf("late Settle = %v, %v", status, err)
	}
	curr, prev, _ = c.Get(key, w1, w0)
	if curr != 2 || prev != 1 {
		t.Fatalf("after late settle: curr %d (want 2, untouched), prev %d (want 1, refunded)", curr, prev)
	}

	// A duplicate settlement still resolves to the original window.
	if _, err := c.Settle(id, 1); !errors.Is(err, ErrReservationAlreadySettled) {
		t.Fatalf("duplicate late settle err = %v", err)
	}
	curr, prev, _ = c.Get(key, w1, w0)
	if curr != 2 || prev != 1 {
		t.Fatalf("after duplicate: curr %d, prev %d, want 2, 1", curr, prev)
	}

	// One more boundary: the aged-out reservation is pruned; its handle now
	// reports unknown rather than mutating any live bucket.
	if err := c.IncrementBy(key, w2, 7); err != nil {
		t.Fatalf("IncrementBy w2: %v", err)
	}
	if status, err := c.Settle(id, 0); !errors.Is(err, ErrReservationNotFound) || status != StatusUnknown {
		t.Fatalf("settle after prune = %v, %v, want unknown/not found", status, err)
	}
	curr, prev, _ = c.Get(key, w2, w1)
	if curr != 7 || prev != 2 {
		t.Fatalf("w2 buckets = curr %d, prev %d, want 7, 2", curr, prev)
	}
}

// TestLocalCounterReservationNoRetroactiveFailure pins the admission rule:
// reservations already accepted keep standing even when a later overrun pushes
// the window past the limit. The overrun is extra occupancy that only affects
// subsequent admission decisions.
func TestLocalCounterReservationNoRetroactiveFailure(t *testing.T) {
	const window = time.Minute
	c := NewLocalLimitCounter(window)
	w0 := time.Unix(3000, 0).UTC().Truncate(window)
	const key = "k"
	const limit = 5

	// Two requests admitted at estimate 2 each: 4 <= 5.
	id1, _ := c.Reserve(key, w0, 2)
	id2, _ := c.Reserve(key, w0, 2)
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 4 {
		t.Fatalf("bucket = %d, want 4", got)
	}

	// A third request must be rejected up front: 4 + 2 > 5. Nothing is
	// reserved for it.
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got+2 > limit {
		// Expected; mirror the limiter's admission check.
	} else {
		t.Fatal("third reservation should not fit under the limit")
	}

	// The second request overruns to 4: window occupancy is now 6, past the
	// limit, but the first request's accepted reservation is not revisited.
	if _, err := c.Settle(id2, 4); err != nil {
		t.Fatalf("overrun settle: %v", err)
	}
	if got, _, _ := c.Get(key, w0, w0.Add(-window)); got != 6 {
		t.Fatalf("bucket = %d, want 6", got)
	}
	// The first request remains a valid, still-open reservation: nothing it
	// was admitted for is retroactively failed.
	if status, err := c.Settle(id1, 2); err != nil || status != StatusSettled {
		t.Fatalf("id1 settle = %v, %v, want settled, nil", status, err)
	}
}

// TestLocalCounterReservationsConcurrent is the concurrency barrier: many
// goroutines reserve and settle behind a single start gate; final occupancy
// must equal the sum of actual costs with no lost updates, and every
// reservation settles exactly once.
func TestLocalCounterReservationsConcurrent(t *testing.T) {
	const window = time.Minute
	c := NewLocalLimitCounter(window)
	w0 := time.Unix(4000, 0).UTC().Truncate(window)

	const goroutines = 200
	start := make(chan struct{})
	var wg sync.WaitGroup
	wg.Add(goroutines)

	var wantTotal int
	var totalMu sync.Mutex

	for i := 0; i < goroutines; i++ {
		i := i
		go func() {
			defer wg.Done()
			<-start // barrier: all goroutines contend at once

			estimate := 3
			id, err := c.Reserve("shared-key", w0, estimate)
			if err != nil {
				t.Errorf("Reserve: %v", err)
				return
			}
			actual := 1 + (i % 5) // 1..5
			if status, err := c.Settle(id, actual); err != nil || status != StatusSettled {
				t.Errorf("Settle = %v, %v", status, err)
				return
			}
			// Repeated settlement must be a no-op error.
			if _, err := c.Settle(id, actual+10); !errors.Is(err, ErrReservationAlreadySettled) {
				t.Errorf("duplicate Settle err = %v", err)
			}
			totalMu.Lock()
			wantTotal += actual
			totalMu.Unlock()
		}()
	}
	close(start)
	wg.Wait()

	got, _, err := c.Get("shared-key", w0, w0.Add(-window))
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	if got != wantTotal {
		t.Fatalf("bucket after concurrent settle = %d, want %d", got, wantTotal)
	}

	// All handles are terminal; the open set must be empty.
	if len(c.reservations) != goroutines {
		t.Fatalf("retained reservations = %d, want %d (terminal entries kept until window eviction)", len(c.reservations), goroutines)
	}
	for id, rsv := range c.reservations {
		if rsv.status != StatusSettled {
			t.Fatalf("reservation %s status = %s, want settled", id, rsv.status)
		}
	}
}

// TestLocalCounterReservationEvictionClearsOpenHandles checks that an open
// reservation cancelled after its window aged out is reported unknown and that
// eviction actually drops the entry set.
func TestLocalCounterReservationEvictionClearsOpenHandles(t *testing.T) {
	const window = time.Minute
	c := NewLocalLimitCounter(window)
	w0 := time.Unix(5000, 0).UTC().Truncate(window)

	id, _ := c.Reserve("k", w0, 2)
	c.IncrementBy("other", w0.Add(2*window), 1) // jump two windows: full reset

	if _, err := c.Cancel(id); !errors.Is(err, ErrReservationNotFound) {
		t.Fatalf("Cancel after eviction err = %v, want ErrReservationNotFound", err)
	}
	if len(c.reservations) != 0 {
		t.Fatalf("reservations after eviction = %d, want 0", len(c.reservations))
	}
}

func TestReservationStatusString(t *testing.T) {
	for _, tt := range []struct {
		status ReservationStatus
		want   string
	}{
		{StatusOpen, "open"},
		{StatusSettled, "settled"},
		{StatusCancelled, "cancelled"},
		{StatusUnknown, "unknown"},
		{ReservationStatus(99), "unknown"},
	} {
		if got := tt.status.String(); got != tt.want {
			t.Errorf("%d.String() = %q, want %q", tt.status, got, tt.want)
		}
	}
}

func TestNewReservationIDUnique(t *testing.T) {
	seen := make(map[string]struct{}, 1000)
	for i := 0; i < 1000; i++ {
		id := newReservationID()
		if _, dup := seen[id]; dup {
			t.Fatalf("duplicate reservation ID %s", id)
		}
		seen[id] = struct{}{}
	}
}
