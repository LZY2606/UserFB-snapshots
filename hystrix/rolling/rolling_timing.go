package rolling

import (
	"math"
	"slices"
	"sort"
	"sync"
	"time"
)

// timingWindow is the number of one-second buckets Timing reads span,
// including the bucket for the current second.
const timingWindow = 60

// Timing maintains time Durations for each time bucket.
//
// Durations are stored at millisecond resolution, which is the resolution
// every derived statistic is reported in. The exact nanosecond sum of each
// bucket is kept alongside so means stay exact. Within a bucket, pending
// samples live in a flat slice and are compacted into a sorted run of
// (millisecond, count) pairs once the bucket stops receiving writes, so a
// full window costs a few kilobytes per second of traffic instead of one
// entry per call.
type Timing struct {
	Buckets map[int64]*timingBucket
	Mutex   *sync.RWMutex

	// hot is the second that most recently received a write; its bucket is
	// compacted as soon as writes move on to a new second.
	hot int64
}

// msCount is one run of identical millisecond values in a compacted bucket.
type msCount struct {
	ms    uint32
	count uint32
}

type timingBucket struct {
	vals   []uint32  // pending millisecond values, sorted once sortedVals is true
	pairs  []msCount // compacted values, sorted by ms
	sumNs  int64     // exact sum of all durations in nanoseconds
	count  uint32    // total number of durations added
	sorted bool      // vals is known to be sorted
}

// NewTiming creates a RollingTiming struct.
func NewTiming() *Timing {
	r := &Timing{
		Buckets: make(map[int64]*timingBucket),
		Mutex:   &sync.RWMutex{},
		hot:     -1,
	}
	return r
}

type byDuration []time.Duration

func (c byDuration) Len() int           { return len(c) }
func (c byDuration) Swap(i, j int)      { c[i], c[j] = c[j], c[i] }
func (c byDuration) Less(i, j int) bool { return c[i] < c[j] }

// inWindow reports whether timestamp is one of the timingWindow whole
// seconds ending at now, now included.
func inWindow(timestamp, now int64) bool {
	return timestamp > now-timingWindow && timestamp <= now
}

// sortVals orders the pending values of a bucket. Caller must hold r.Mutex.
func (b *timingBucket) sortVals() {
	if b.sorted {
		return
	}
	slices.Sort(b.vals)
	b.sorted = true
}

// compact folds the pending values into the sorted pairs run and releases
// the pending buffer. Caller must hold r.Mutex.
func (b *timingBucket) compact() {
	if len(b.vals) == 0 {
		return
	}
	b.sortVals()

	// Run-length encode the pending values, then merge with the existing
	// pairs run; both are sorted by ms.
	encoded := make([]msCount, 0, len(b.vals))
	for _, v := range b.vals {
		if n := len(encoded); n > 0 && encoded[n-1].ms == v {
			encoded[n-1].count++
		} else {
			encoded = append(encoded, msCount{ms: v, count: 1})
		}
	}

	merged := make([]msCount, 0, len(b.pairs)+len(encoded))
	i, j := 0, 0
	for i < len(b.pairs) && j < len(encoded) {
		switch {
		case b.pairs[i].ms < encoded[j].ms:
			merged = append(merged, b.pairs[i])
			i++
		case b.pairs[i].ms > encoded[j].ms:
			merged = append(merged, encoded[j])
			j++
		default:
			merged = append(merged, msCount{ms: b.pairs[i].ms, count: b.pairs[i].count + encoded[j].count})
			i++
			j++
		}
	}
	merged = append(merged, b.pairs[i:]...)
	merged = append(merged, encoded[j:]...)

	b.pairs = merged
	b.vals = nil
}

// countLE returns how many samples in the bucket are at most v milliseconds.
// Pending values must be sorted first. Caller must hold r.Mutex.
func (b *timingBucket) countLE(v uint32) int64 {
	n := sort.Search(len(b.pairs), func(i int) bool { return b.pairs[i].ms > v })
	total := int64(0)
	for _, p := range b.pairs[:n] {
		total += int64(p.count)
	}
	total += int64(sort.Search(len(b.vals), func(i int) bool { return b.vals[i] > v }))
	return total
}

// windowCountLE sums countLE over every bucket in the window ending at now.
// Caller must hold r.Mutex.
func (r *Timing) windowCountLE(now int64, v uint32) int64 {
	total := int64(0)
	for timestamp, b := range r.Buckets {
		if inWindow(timestamp, now) {
			total += b.countLE(v)
		}
	}
	return total
}

// SortedDurations returns an array of time.Duration sorted from shortest
// to longest that have occurred in the last 60 seconds. Durations are
// returned at the millisecond resolution they are stored in.
func (r *Timing) SortedDurations() []time.Duration {
	r.Mutex.RLock()
	defer r.Mutex.RUnlock()

	var durations byDuration
	now := time.Now().Unix()

	for timestamp, b := range r.Buckets {
		if !inWindow(timestamp, now) {
			continue
		}
		for _, p := range b.pairs {
			d := time.Duration(p.ms) * time.Millisecond
			for i := uint32(0); i < p.count; i++ {
				durations = append(durations, d)
			}
		}
		for _, v := range b.vals {
			durations = append(durations, time.Duration(v)*time.Millisecond)
		}
	}

	sort.Sort(durations)

	return durations
}

func (r *Timing) removeOldBuckets() {
	now := time.Now().Unix()

	for timestamp := range r.Buckets {
		if !inWindow(timestamp, now) {
			delete(r.Buckets, timestamp)
		}
	}
}

// Add appends the time.Duration given to the current time bucket.
func (r *Timing) Add(duration time.Duration) {
	ms := uint32(duration.Nanoseconds() / int64(time.Millisecond))
	ns := duration.Nanoseconds()
	now := time.Now().Unix()

	r.Mutex.Lock()
	defer r.Mutex.Unlock()

	if now != r.hot {
		// Writes moved to a new second: compact the bucket they leave
		// behind so it stops holding one slot per call.
		if b, ok := r.Buckets[r.hot]; ok {
			b.compact()
		}
		r.hot = now
	}

	b, ok := r.Buckets[now]
	if !ok {
		b = &timingBucket{sorted: true}
		r.Buckets[now] = b
	}
	if b.sorted && len(b.vals) > 0 && ms < b.vals[len(b.vals)-1] {
		b.sorted = false
	}
	b.vals = append(b.vals, ms)
	b.sumNs += ns
	b.count++

	r.removeOldBuckets()
}

// Percentile computes the percentile given with a linear interpolation.
func (r *Timing) Percentile(p float64) uint32 {
	r.Mutex.Lock()
	defer r.Mutex.Unlock()

	now := time.Now().Unix()
	var total int64
	var hi uint32
	for timestamp, b := range r.Buckets {
		if !inWindow(timestamp, now) {
			continue
		}
		b.sortVals()
		total += int64(b.count)
		if n := len(b.pairs); n > 0 && b.pairs[n-1].ms > hi {
			hi = b.pairs[n-1].ms
		}
		if n := len(b.vals); n > 0 && b.vals[n-1] > hi {
			hi = b.vals[n-1]
		}
	}
	if total == 0 {
		return 0
	}

	// Find the smallest millisecond value whose cumulative count reaches
	// the ordinal; that is exactly the value of the sample sitting at the
	// ordinal in the sorted window.
	rank := r.ordinal(int(total), p)
	lo := uint32(0)
	for lo < hi {
		mid := lo + (hi-lo)/2
		if r.windowCountLE(now, mid) >= rank {
			hi = mid
		} else {
			lo = mid + 1
		}
	}

	return lo
}

func (r *Timing) ordinal(length int, percentile float64) int64 {
	if percentile == 0 && length > 0 {
		return 1
	}

	return int64(math.Ceil((percentile / float64(100)) * float64(length)))
}

// Mean computes the average timing in the last 60 seconds.
func (r *Timing) Mean() uint32 {
	r.Mutex.RLock()
	defer r.Mutex.RUnlock()

	now := time.Now().Unix()
	var sumNs, count int64
	for timestamp, b := range r.Buckets {
		if !inWindow(timestamp, now) {
			continue
		}
		sumNs += b.sumNs
		count += int64(b.count)
	}
	if count == 0 {
		return 0
	}

	return uint32((sumNs / count) / int64(time.Millisecond))
}
