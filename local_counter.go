package httprate

import (
	"sync"
	"time"

	"github.com/zeebo/xxh3"
)

// ringWindows is how many fixed windows the in-memory counter keeps at once.
// Two windows back the sliding-window estimate exposed through Get; the extra
// slots absorb increments that arrive after a window rollover (e.g. a caller
// computing the window itself on a slow path) without disturbing the current
// window or any other key.
const ringWindows = 4

// NewLocalLimitCounter creates an instance of localCounter,
// which is an in-memory implementation of http.LimitCounter.
//
// All methods are guaranteed to always return nil error.
func NewLocalLimitCounter(windowLength time.Duration) *localCounter {
	return &localCounter{
		windowLength: windowLength,
		head:         -1,
		ring:         make([]counterWindow, ringWindows),
	}
}

var _ LimitCounter = (*localCounter)(nil)

// counterWindow holds the per-key counts for one fixed window. A ring slot is
// only ever associated with a single window at a time: when the slot is reused
// for a new window the old map is dropped whole, so counts from different
// windows can never mix and the big map of a one-off burst becomes garbage.
type counterWindow struct {
	counter map[uint64]int
}

type localCounter struct {
	mu           sync.Mutex
	windowLength time.Duration
	// head is the ring index of headWindow, or -1 before the first use.
	head       int
	headWindow time.Time
	ring       []counterWindow
}

func (c *localCounter) IncrementBy(key string, currentWindow time.Time, amount int) error {
	hkey := limitCounterKey(key)

	c.mu.Lock()
	defer c.mu.Unlock()

	c.advanceLocked(currentWindow)
	c.addLocked(hkey, currentWindow, amount)
	return nil
}

func (c *localCounter) Get(key string, currentWindow, previousWindow time.Time) (int, int, error) {
	hkey := limitCounterKey(key)

	c.mu.Lock()
	defer c.mu.Unlock()

	// Read-only: a Get must never move the window grid or evict anything, even
	// when handed a window far in the future. Writes (IncrementBy) own the
	// rollover, matching the previous RWMutex-based implementation.
	curr := c.countLocked(hkey, currentWindow)
	prev := c.countLocked(hkey, previousWindow)
	return curr, prev, nil
}

func (c *localCounter) Config(requestLimit int, windowLength time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.windowLength = windowLength
	// A new window length means a fresh window grid; old counts no longer line up.
	c.resetLocked()
	c.headWindow = time.Now().UTC().Truncate(windowLength)
}

func (c *localCounter) Increment(key string, currentWindow time.Time) error {
	return c.IncrementBy(key, currentWindow, 1)
}

// checkAndIncrement is the atomic decide-and-count path used by the rate
// limiter itself: under a single lock acquisition it rejects the request once
// the window's count would cross limit, otherwise books increment and allows
// it. The current-window count therefore can never exceed limit under any
// concurrency, and a slow response writer cannot hold up another request
// because every header write happens outside the lock.
//
// It returns the window count observed before the (possible) increment and
// whether the request is allowed.
func (c *localCounter) checkAndIncrement(key string, currentWindow time.Time, limit, increment int) (rate int, allowed bool) {
	hkey := limitCounterKey(key)
	// The critical section does no I/O and never calls user code; every header
	// write happens in OnLimit after this returns, so a slow response writer
	// never makes another request wait here.
	c.mu.Lock()
	defer c.mu.Unlock()

	c.advanceLocked(currentWindow)

	curr := c.countLocked(hkey, currentWindow)
	if curr+increment > limit {
		return curr, false
	}
	c.addLocked(hkey, currentWindow, increment)
	return curr, true
}

// advanceLocked brings the ring forward up to currentWindow. A slot reused for
// a new window drops its previous map entirely (rather than clearing it in
// place): map bucket arrays keep their high-water mark when cleared, which
// would pin the memory of a window that briefly saw hundreds of thousands of
// distinct keys forever. Dropping the map lets the GC reclaim it once the
// window ages out.
func (c *localCounter) advanceLocked(currentWindow time.Time) {
	if c.head < 0 {
		c.head = 0
		c.headWindow = currentWindow
		return
	}

	if !currentWindow.After(c.headWindow) {
		return
	}

	steps := int(currentWindow.Sub(c.headWindow) / c.windowLength)
	if steps <= 0 {
		// currentWindow is later than the head but does not land on this
		// counter's window grid (a caller computing windows with a different
		// alignment). Reusing the head map would mix two windows; start a clean
		// ring on the caller's grid instead. Consistent callers (the normal
		// case) always advance by whole window lengths and never hit this.
		c.resetLocked()
		c.head = 0
		c.headWindow = currentWindow
		return
	}
	if steps > len(c.ring) {
		// Jumped past everything retained: start clean instead of churning the
		// whole ring with empty windows.
		c.resetLocked()
		c.head = 0
		c.headWindow = currentWindow
		return
	}

	for i := 0; i < steps; i++ {
		c.head = (c.head + 1) % len(c.ring)
		// Release the aged-out window's map; it is recreated lazily on the
		// first increment so quiet windows cost nothing.
		c.ring[c.head] = counterWindow{}
		c.headWindow = c.headWindow.Add(c.windowLength)
	}
	// Grid-aligned callers make this a no-op; it keeps the head invariant exact
	// for callers that compute windows themselves.
	c.headWindow = currentWindow
}

// addLocked records amount for hkey in the named window. A write for a window
// that has already aged out of the ring is ignored: it can never overwrite the
// current window or another key's count.
func (c *localCounter) addLocked(hkey uint64, window time.Time, amount int) {
	if amount == 0 {
		return
	}
	idx, ok := c.slotLocked(window)
	if !ok {
		return
	}
	w := &c.ring[idx]
	if w.counter == nil {
		w.counter = make(map[uint64]int)
	}
	w.counter[hkey] += amount
}

func (c *localCounter) countLocked(hkey uint64, window time.Time) int {
	idx, ok := c.slotLocked(window)
	if !ok {
		return 0
	}
	return c.ring[idx].counter[hkey]
}

// slotLocked maps a window to its ring slot. A window older than the tail has
// been evicted and reports false.
func (c *localCounter) slotLocked(window time.Time) (int, bool) {
	if c.head < 0 || window.After(c.headWindow) {
		return 0, false
	}
	steps := int(c.headWindow.Sub(window) / c.windowLength)
	if steps < 0 || steps >= len(c.ring) {
		return 0, false
	}
	return (c.head - steps + len(c.ring)) % len(c.ring), true
}

func (c *localCounter) resetLocked() {
	for i := range c.ring {
		c.ring[i] = counterWindow{}
	}
	c.head = -1
	c.headWindow = time.Time{}
}

func limitCounterKey(key string) uint64 {
	return xxh3.HashString(key)
}
