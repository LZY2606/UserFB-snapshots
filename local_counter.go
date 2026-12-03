package httprate

import (
	"sync"
	"time"

	"github.com/zeebo/xxh3"
)

// NewLocalLimitCounter creates an instance of localCounter,
// which is an in-memory implementation of http.LimitCounter.
//
// It also implements ReservationCounter: estimates are charged into the window
// bucket immediately and reconciled by a one-shot settlement. Reservations are
// retained for one extra window so a late settlement still hits the window the
// reservation was created in, never the window active at settlement time.
//
// All methods are guaranteed to always return nil error apart from reservation
// state errors (duplicate, cancelled, unknown).
func NewLocalLimitCounter(windowLength time.Duration) *localCounter {
	return &localCounter{
		windowLength:     windowLength,
		latestWindow:     time.Now().UTC(),
		latestCounters:   make(map[uint64]int),
		previousCounters: make(map[uint64]int),
		reservations:     make(map[string]*reservation),
	}
}

var (
	_ LimitCounter       = (*localCounter)(nil)
	_ ReservationCounter = (*localCounter)(nil)
)

type localCounter struct {
	windowLength     time.Duration
	latestWindow     time.Time
	latestCounters   map[uint64]int
	previousCounters map[uint64]int
	// reservations are keyed by their opaque ID and reference the window they
	// were created in. Entries survive one eviction cycle and are dropped with
	// their window; a settlement arriving after that returns StatusUnknown.
	reservations map[string]*reservation
	mu           sync.RWMutex
}

// reservation records everything needed to reconcile an estimate against the
// original window after the handler finishes, possibly in a later window.
type reservation struct {
	hkey     uint64
	window   time.Time
	estimate int
	status   ReservationStatus
}

func (c *localCounter) SupportsReservations() bool { return true }

func (c *localCounter) IncrementBy(key string, currentWindow time.Time, amount int) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.evict(currentWindow)

	hkey := limitCounterKey(key)

	count, _ := c.latestCounters[hkey]
	c.latestCounters[hkey] = count + amount

	return nil
}

func (c *localCounter) Get(key string, currentWindow, previousWindow time.Time) (int, int, error) {
	c.mu.RLock()
	defer c.mu.RUnlock()

	if c.latestWindow == currentWindow {
		curr, _ := c.latestCounters[limitCounterKey(key)]
		prev, _ := c.previousCounters[limitCounterKey(key)]
		return curr, prev, nil
	}

	if c.latestWindow == previousWindow {
		prev, _ := c.latestCounters[limitCounterKey(key)]
		return 0, prev, nil
	}

	return 0, 0, nil
}

func (c *localCounter) Config(requestLimit int, windowLength time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.windowLength = windowLength
	c.latestWindow = time.Now().UTC().Truncate(windowLength)
}

func (c *localCounter) Increment(key string, currentWindow time.Time) error {
	return c.IncrementBy(key, currentWindow, 1)
}

// Reserve charges estimatedCost into currentWindow immediately, so it counts
// toward the admission of subsequent requests in that window.
func (c *localCounter) Reserve(key string, currentWindow time.Time, estimatedCost int) (string, error) {
	if estimatedCost < 0 {
		return "", ErrInvalidCost
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	c.evict(currentWindow)

	hkey := limitCounterKey(key)
	c.latestCounters[hkey] += estimatedCost

	id := newReservationID()
	c.reservations[id] = &reservation{
		hkey:     hkey,
		window:   currentWindow,
		estimate: estimatedCost,
		status:   StatusOpen,
	}
	return id, nil
}

// Settle reconciles the estimate once, in the reservation's original window.
// A smaller actual cost refunds the difference; a larger one adds the overrun.
// The new window's bucket is never touched.
func (c *localCounter) Settle(reservationID string, actualCost int) (ReservationStatus, error) {
	if actualCost < 0 {
		return StatusUnknown, ErrInvalidCost
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	rsv, ok := c.reservations[reservationID]
	if !ok {
		return StatusUnknown, ErrReservationNotFound
	}
	switch rsv.status {
	case StatusSettled:
		return StatusSettled, ErrReservationAlreadySettled
	case StatusCancelled:
		return StatusCancelled, ErrReservationCancelled
	}

	c.adjust(rsv, actualCost)
	rsv.status = StatusSettled
	return StatusSettled, nil
}

// Cancel closes the reservation without refunding: the estimate stays charged
// to the original window. A later Settle fails with ErrReservationCancelled.
func (c *localCounter) Cancel(reservationID string) (ReservationStatus, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	rsv, ok := c.reservations[reservationID]
	if !ok {
		return StatusUnknown, ErrReservationNotFound
	}
	if rsv.status == StatusSettled {
		return StatusSettled, ErrReservationAlreadySettled
	}
	if rsv.status == StatusCancelled {
		return StatusCancelled, ErrReservationCancelled
	}

	rsv.status = StatusCancelled
	return StatusCancelled, nil
}

// adjust moves the window bucket of the reservation's key by the difference
// between actual and estimated cost, regardless of whether that window is the
// latest one or the retained previous one. Buckets never go negative.
func (c *localCounter) adjust(rsv *reservation, actualCost int) {
	delta := actualCost - rsv.estimate
	if delta == 0 {
		return
	}
	switch {
	case rsv.window.Equal(c.latestWindow):
		c.latestCounters[rsv.hkey] = clampNonNegative(c.latestCounters[rsv.hkey] + delta)
	case rsv.window.Equal(c.latestWindow.Add(-c.windowLength)):
		c.previousCounters[rsv.hkey] = clampNonNegative(c.previousCounters[rsv.hkey] + delta)
	}
	// If the window already aged out, nothing to adjust: its estimate was
	// counted while it mattered and its bucket has been pruned.
}

func clampNonNegative(v int) int {
	if v < 0 {
		return 0
	}
	return v
}

func (c *localCounter) evict(currentWindow time.Time) {
	if c.latestWindow.Equal(currentWindow) {
		return
	}

	previousWindow := currentWindow.Add(-c.windowLength)
	if c.latestWindow.Equal(previousWindow) {
		c.latestWindow = currentWindow
		// Shift the windows without map re-allocation.
		clear(c.previousCounters)
		c.latestCounters, c.previousCounters = c.previousCounters, c.latestCounters
		c.pruneReservations(previousWindow)
		return
	}

	c.latestWindow = currentWindow

	clear(c.previousCounters)
	clear(c.latestCounters)
	c.pruneReservations(currentWindow.Add(-c.windowLength))
}

// pruneReservations drops every reservation whose window has aged out of the
// retained (latest + previous) pair. Terminal entries are kept while their
// window survives so duplicate settlements keep reporting the precise status
// (already settled / cancelled); once the window is gone they return
// StatusUnknown, matching the underlying bucket lifecycle.
func (c *localCounter) pruneReservations(previousWindow time.Time) {
	for id, rsv := range c.reservations {
		if rsv.window.Before(previousWindow) {
			delete(c.reservations, id)
		}
	}
}

func limitCounterKey(key string) uint64 {
	return xxh3.HashString(key)
}
