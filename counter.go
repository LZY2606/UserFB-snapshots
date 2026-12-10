package gobreaker

// Counts holds the numbers of requests and their successes/failures/exclusions.
// CircuitBreaker clears the internal Counts either
// on the change of the state or at the closed-state intervals.
// Counts ignores the results of the requests sent before clearing.
type Counts struct {
	Requests             uint32
	TotalSuccesses       uint32
	TotalFailures        uint32
	TotalExclusions      uint32
	ConsecutiveSuccesses uint32
	ConsecutiveFailures  uint32
}

func (c *Counts) onRequest() {
	c.Requests++
}

func (c *Counts) onSuccess() {
	c.TotalSuccesses++
	c.ConsecutiveSuccesses++
	c.ConsecutiveFailures = 0
}

func (c *Counts) onFailure() {
	c.TotalFailures++
	c.ConsecutiveFailures++
	c.ConsecutiveSuccesses = 0
}

func (c *Counts) onExclusion() {
	c.TotalExclusions++
}

func (c *Counts) validRequests() uint32 {
	if c.Requests < c.TotalExclusions {
		return 0
	}
	return c.Requests - c.TotalExclusions
}

func (c *Counts) clear() {
	c.Requests = 0
	c.TotalSuccesses = 0
	c.TotalFailures = 0
	c.TotalExclusions = 0
	c.ConsecutiveSuccesses = 0
	c.ConsecutiveFailures = 0
}

// resultEvent is one completed success/failure, recorded in the order the
// results were reported (return order). age is the bucket tick in which the
// corresponding request was started; window membership is decided by that
// start age, never by the completion time.
type resultEvent struct {
	age  uint64
	kind uint8 // eventSuccess or eventFailure
}

const (
	eventNone uint8 = iota
	eventSuccess
	eventFailure
)

// compactionMinEvents is the event-log size at which dead events may be
// physically removed. Compaction is amortized O(1) per event because it only
// runs once the retained log is dominated by already-expired events.
const compactionMinEvents = 8192

type rollingCounts struct {
	Counts

	age     uint64
	buckets []Counts

	// events is the completion-ordered log of success/failure results.
	// Dead (aged-out) events may stay in the slice until compaction; run
	// maintenance accounts for them through the expiry batches below.
	events []resultEvent

	// ageEvents[age%n] holds the indices into events of the results whose
	// requests started in bucket tick age. Each batch is processed exactly
	// once, when that tick's bucket rolls out of the window.
	ageEvents [][]int

	// aliveEvents is the number of events whose start tick is still in window.
	aliveEvents int

	// runKind/runFirst describe the trailing same-kind run of the current
	// in-window completion stream. runFirst is the append index of the run's
	// first event; every later appended event shares runKind until a switch or
	// a full run rebuild.
	runKind  uint8
	runFirst int
}

func newRollingCounts(numBuckets int64) *rollingCounts {
	if numBuckets < 0 {
		numBuckets = 0
	}
	n := int(numBuckets)
	return &rollingCounts{
		buckets:   make([]Counts, n),
		ageEvents: make([][]int, n),
	}
}

func (rc *rollingCounts) numBuckets() uint64 {
	return uint64(len(rc.buckets))
}

func (rc *rollingCounts) index(age uint64) uint64 {
	if len(rc.buckets) == 0 {
		return 0
	}
	return age % uint64(len(rc.buckets))
}

func (rc *rollingCounts) current() uint64 {
	return rc.index(rc.age)
}

// accepts reports whether a result reported for a request started in bucket
// age still belongs to the window at the current age. The window holds
// exactly len(buckets) consecutive start ticks: current-age ... current-age-n+1.
func (rc *rollingCounts) accepts(age uint64) bool {
	n := rc.numBuckets()
	if n == 0 {
		return false
	}
	if age > rc.age {
		return false
	}
	return rc.age-age < n
}

func (rc *rollingCounts) onRequest() {
	rc.Counts.onRequest()
	rc.buckets[rc.current()].onRequest()
}

func (rc *rollingCounts) onSuccess(age uint64) {
	if !rc.accepts(age) {
		return
	}

	rc.Counts.onSuccess()
	rc.buckets[rc.index(age)].onSuccess()
	rc.appendEvent(age, eventSuccess)
}

func (rc *rollingCounts) onFailure(age uint64) {
	if !rc.accepts(age) {
		return
	}

	rc.Counts.onFailure()
	rc.buckets[rc.index(age)].onFailure()
	rc.appendEvent(age, eventFailure)
}

func (rc *rollingCounts) onExclusion(age uint64) {
	if !rc.accepts(age) {
		return
	}

	rc.Counts.onExclusion()
	rc.buckets[rc.index(age)].onExclusion()
}

// appendEvent records a completion at the tail of the return-ordered log and
// extends the tracked trailing run in O(1). The aggregate consecutive counters
// have already been updated by Counts.onSuccess/onFailure.
func (rc *rollingCounts) appendEvent(age uint64, kind uint8) {
	idx := len(rc.events)
	rc.events = append(rc.events, resultEvent{age: age, kind: kind})
	rc.ageEvents[rc.index(age)] = append(rc.ageEvents[rc.index(age)], idx)
	rc.aliveEvents++

	if rc.runKind != kind {
		rc.runKind = kind
		rc.runFirst = idx
	}
}

func (rc *rollingCounts) clear() {
	rc.Counts.clear()

	rc.age = 0
	rc.events = nil
	rc.ageEvents = make([][]int, len(rc.buckets))
	rc.aliveEvents = 0
	rc.runKind = eventNone
	rc.runFirst = 0

	for i := range rc.buckets {
		rc.buckets[i].clear()
	}
}

// roll advances the window by one bucket tick: the ring slot wrapping to the
// new current index holds the bucket that just aged out. Its additive counts
// are subtracted from the aggregate in O(1), its result-event batch is removed
// from the run accounting in O(batch size), and the slot is reused.
func (rc *rollingCounts) roll() {
	rc.rollTick()
	rc.expireTickEvents()
	rc.maybeCompact()
}

// rollTick performs the O(1) bucket rotation.
func (rc *rollingCounts) rollTick() {
	rc.age++
	if len(rc.buckets) == 0 {
		return
	}

	current := rc.current()
	rc.subtract(current)
	rc.buckets[current].clear()
}

// expireTickEvents processes the result batch of the start tick that aged out
// with the latest roll. Each event is processed exactly once.
func (rc *rollingCounts) expireTickEvents() {
	n := rc.numBuckets()
	if n == 0 || rc.age < n {
		// No full window has elapsed yet; the wrapping slot was never used
		// by a real tick.
		return
	}

	slot := rc.current() // == (rc.age - n) % n
	batch := rc.ageEvents[slot]
	if len(batch) == 0 {
		return
	}

	boundaryTouched := false
	for _, idx := range batch {
		rc.aliveEvents--
		if idx < rc.runFirst {
			// The expired event lies before the tracked trailing run. Removing
			// an opposite-kind boundary there can splice an older same-kind
			// run onto the current one, so the run must be rebuilt exactly.
			boundaryTouched = true
			continue
		}
		if rc.runKind != eventNone {
			// The event belongs to the tracked trailing run (every append at
			// or after runFirst shares runKind in completion order).
			switch rc.runKind {
			case eventSuccess:
				if rc.ConsecutiveSuccesses > 0 {
					rc.ConsecutiveSuccesses--
				}
			case eventFailure:
				if rc.ConsecutiveFailures > 0 {
					rc.ConsecutiveFailures--
				}
			}
		}
	}
	rc.ageEvents[slot] = nil

	if boundaryTouched || (rc.ConsecutiveSuccesses == 0 && rc.ConsecutiveFailures == 0) {
		// Rebuild the exact trailing run from the surviving log. In the common
		// long-stable-run case expiries only remove run members and the O(1)
		// decrement above is enough; a rebuild is only needed when a boundary
		// is removed or the whole run drains, and its backward scan is
		// amortized over the events it visits.
		rc.rebuildRun()
	}
}

// rebuildRun replays the log backwards over events still in the window and
// restores the exact trailing run plus its append index.
func (rc *rollingCounts) rebuildRun() {
	n := rc.numBuckets()
	cur := rc.age

	kind := eventNone
	runFirst := -1
	length := uint32(0)

	for i := len(rc.events) - 1; i >= 0; i-- {
		event := rc.events[i]
		if cur-event.age >= n {
			continue
		}
		if kind == eventNone {
			kind = event.kind
			runFirst = i
			length = 1
		} else if event.kind == kind {
			runFirst = i
			length++
		} else {
			break
		}
	}

	rc.runKind = kind
	if runFirst < 0 {
		rc.runFirst = 0
	} else {
		rc.runFirst = runFirst
	}
	rc.ConsecutiveSuccesses = 0
	rc.ConsecutiveFailures = 0
	switch kind {
	case eventSuccess:
		rc.ConsecutiveSuccesses = length
	case eventFailure:
		rc.ConsecutiveFailures = length
	}
}

// rebuildFromEvents rebuilds the per-age index and the trailing run from the
// event log, e.g. after injecting shared state that only carries events.
func (rc *rollingCounts) rebuildFromEvents() {
	n := rc.numBuckets()
	rc.ageEvents = make([][]int, n)
	rc.aliveEvents = 0
	for i, event := range rc.events {
		if n > 0 && rc.age-event.age < n && event.age <= rc.age {
			rc.ageEvents[event.age%n] = append(rc.ageEvents[event.age%n], i)
			rc.aliveEvents++
		}
	}
	rc.rebuildRun()
}

// maybeCompact removes aged-out events from the retained log and rebuilds the
// index/run state. The trigger keeps the log bounded by the in-window result
// count plus a small dead tail, and the scan is amortized over appended events.
func (rc *rollingCounts) maybeCompact() {
	if len(rc.events) < compactionMinEvents {
		return
	}
	if len(rc.events) <= 2*rc.aliveEvents {
		return
	}

	n := rc.numBuckets()
	cur := rc.age
	kept := rc.events[:0]
	for _, event := range rc.events {
		if cur-event.age < n {
			kept = append(kept, event)
		}
	}
	rc.events = kept
	rc.rebuildFromEvents()
}

// liveEvents returns the completion events whose start bucket is still inside
// the window, in completion order.
func (rc *rollingCounts) liveEvents() []resultEvent {
	n := rc.numBuckets()
	cur := rc.age
	live := make([]resultEvent, 0, rc.aliveEvents)
	for _, event := range rc.events {
		if event.age <= cur && cur-event.age < n {
			live = append(live, event)
		}
	}
	return live
}

// subtract removes the additive counters stored in ring slot oldest from the
// aggregate. It never scans the other buckets: every live bucket contributes
// exactly its own counts to the aggregate.
func (rc *rollingCounts) subtract(oldest uint64) {
	length := rc.numBuckets()
	if length == 0 {
		return
	}

	oldest = oldest % length
	bucket := rc.buckets[oldest]

	if rc.Requests >= bucket.Requests {
		rc.Requests -= bucket.Requests
	} else {
		rc.Requests = 0
	}

	if rc.TotalSuccesses >= bucket.TotalSuccesses {
		rc.TotalSuccesses -= bucket.TotalSuccesses
	} else {
		rc.TotalSuccesses = 0
	}

	if rc.TotalFailures >= bucket.TotalFailures {
		rc.TotalFailures -= bucket.TotalFailures
	} else {
		rc.TotalFailures = 0
	}

	if rc.TotalExclusions >= bucket.TotalExclusions {
		rc.TotalExclusions -= bucket.TotalExclusions
	} else {
		rc.TotalExclusions = 0
	}
}

func (rc *rollingCounts) grow(age uint64) {
	if age <= rc.age {
		return
	}

	diff := age - rc.age
	n := rc.numBuckets()
	if n == 0 {
		rc.age = age
		return
	}

	if diff >= n {
		// The whole window has aged out (or more): drop everything instead
		// of rotating through thousands of buckets.
		rc.clear()
		rc.age = age
		return
	}

	for range diff {
		rc.roll()
	}
}

func (rc *rollingCounts) bucketAt(index int) Counts {
	bucketLen := len(rc.buckets)
	if bucketLen == 0 {
		return Counts{}
	}

	idx := (index%bucketLen + bucketLen) % bucketLen
	if idx < 0 {
		return Counts{}
	}

	bucketIndex := (rc.current() + uint64(idx)) % uint64(bucketLen)
	return rc.buckets[bucketIndex]
}
