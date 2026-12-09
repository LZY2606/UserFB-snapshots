package tachymeter

import (
	"fmt"
	"math"
	"math/bits"
	"time"
)

// Calc summarizes Tachymeter sample data
// and returns it in the form of a *Metrics.
func (m *Tachymeter) Calc() *Metrics {
	metrics := &Metrics{}

	// calcMu serializes Calc calls so the reused
	// scratch buffers never race across goroutines;
	// each call still returns an independent *Metrics.
	m.calcMu.Lock()
	defer m.calcMu.Unlock()

	// Snapshot the sample window and counts. The
	// RLock blocks Reset while the ring is read;
	// concurrent AddTime calls only touch a single
	// slot and cannot disturb the snapshot once a
	// slot has been copied.
	m.mu.RLock()

	count := m.count.Load()
	if count == 0 {
		m.mu.RUnlock()
		return metrics
	}

	metrics.Count = int(count)
	n := int(min(count, m.size))
	metrics.Samples = n

	// Read the ring from its oldest live slot so
	// the snapshot always holds the most recent
	// min(Count, Size) events, regardless of wraps.
	if cap(m.scratch) < n {
		m.scratch = make([]int64, n)
	}
	ts := timeSlice(m.scratch[:n])
	if count >= m.size {
		idx := count % m.size
		for i := range ts {
			ts[i] = m.times[idx].Load()
			idx++
			if idx == m.size {
				idx = 0
			}
		}
	} else {
		for i := range ts {
			ts[i] = m.times[i].Load()
		}
	}
	wallTime := time.Duration(m.wallTime.Load())

	m.mu.RUnlock()

	// Single pass: cumulative sum, harmonic-mean
	// reciprocals, min and max.
	var sum int64
	var recip float64
	minV, maxV := ts[0], ts[0]
	for _, v := range ts {
		sum += v
		recip += 1 / float64(v)
		if v < minV {
			minV = v
		}
		if v > maxV {
			maxV = v
		}
	}

	metrics.Time.Cumulative = time.Duration(sum)
	metrics.Time.Avg = time.Duration(sum / int64(n))
	metrics.Time.HMean = time.Duration(float64(n) / recip)
	metrics.Time.Min = time.Duration(minV)
	metrics.Time.Max = time.Duration(maxV)
	metrics.Time.Range = time.Duration(maxV - minV)

	var rateTime float64
	switch {
	case wallTime != 0:
		rateTime = float64(metrics.Count) / float64(wallTime)
	case metrics.Time.Cumulative != 0:
		rateTime = float64(metrics.Samples) / float64(metrics.Time.Cumulative)
	}
	metrics.Rate.Second = rateTime * 1e9

	// Percentiles are nearest-rank: the smallest
	// observed value for which at least pm/1000 of
	// the samples are no greater. Ranks are integer
	// ceil so no floating-point boundary is missed.
	pm := [...]int{500, 750, 950, 990, 999}
	pIdx := [5]int{}
	for i, p := range pm {
		pIdx[i] = (n*p+999)/1000 - 1
	}

	// Long/short 5% keep their historical rounded
	// slice boundaries; only ordering support differs.
	rShort := int(float64(n)*0.05 + 0.5)
	rLong := int(float64(n)*0.95 + 0.5)

	// Quickselect only the needed ranks, in ascending
	// order, narrowing the search window each time.
	rng := uint64(n)*0x9e3779b97f4a7c15 ^ uint64(ts[n/2])
	if rng == 0 {
		rng = 1
	}
	lo, hi := 0, n

	// Short 5%: after selecting rank rShort-1, the
	// prefix holds exactly the rShort smallest values.
	var shortSum int64
	if rShort > 1 {
		quickSelect(ts, lo, hi, rShort-1, &rng)
		for _, v := range ts[:rShort] {
			shortSum += v
		}
		lo = rShort - 1
	}

	// Percentile ranks, skipping any already placed.
	for _, idx := range pIdx {
		if idx < lo {
			continue
		}
		quickSelect(ts, lo, hi, idx, &rng)
		lo = idx
	}
	metrics.Time.P50 = time.Duration(ts[pIdx[0]])
	metrics.Time.P75 = time.Duration(ts[pIdx[1]])
	metrics.Time.P95 = time.Duration(ts[pIdx[2]])
	metrics.Time.P99 = time.Duration(ts[pIdx[3]])
	metrics.Time.P999 = time.Duration(ts[pIdx[4]])

	// Long 5%: once rank rLong is placed, the suffix
	// holds exactly the n-rLong largest values.
	var longSum int64
	if n-rLong > 1 {
		if rLong > lo {
			quickSelect(ts, lo, hi, rLong, &rng)
			lo = rLong
		}
		for _, v := range ts[rLong:] {
			longSum += v
		}
	}
	if rShort <= 1 {
		metrics.Time.Short5p = metrics.Time.Min
	} else {
		metrics.Time.Short5p = time.Duration(shortSum / int64(rShort))
	}
	if n-rLong <= 1 {
		metrics.Time.Long5p = metrics.Time.Max
	} else {
		metrics.Time.Long5p = time.Duration(longSum / int64(n-rLong))
	}

	// Final pass: squared deviations for StdDev and
	// the histogram tally share one walk of the data.
	if cap(m.hCounts) < m.hBins {
		m.hCounts = make([]uint64, m.hBins)
	}
	counts := m.hCounts[:m.hBins]
	clear(counts)
	span := maxV - minV
	var sqSum float64
	mean := int64(metrics.Time.Avg)
	if span == 0 {
		counts[0] = uint64(n)
		for _, v := range ts {
			d := float64(v - mean)
			sqSum += d * d
		}
	} else {
		bins := uint64(m.hBins)
		sp := uint64(span)
		// Typical durations keep the product inside 64
		// bits, where a single divide is enough; the
		// 128-bit path only runs when it would overflow.
		fast := math.MaxUint64 / bins
		for _, v := range ts {
			d := float64(v - mean)
			sqSum += d * d
			off := uint64(v - minV)
			var bin uint64
			if off <= fast {
				bin = off * bins / sp
			} else {
				hi, lo := bits.Mul64(off, bins)
				bin, _ = bits.Div64(hi, lo, sp)
			}
			// The max value sits exactly on the top
			// boundary; clamp it into the last bin.
			if bin >= bins {
				bin = bins - 1
			}
			counts[bin]++
		}
	}
	metrics.Time.StdDev = time.Duration(math.Sqrt(sqSum / float64(n)))
	metrics.Histogram, metrics.HistogramBinSize =
		buildHistogram(minV, maxV, span, m.hBins, counts)

	return metrics
}

// quickSelect rearranges ts[lo:hi] so that ts[k] holds
// the value occupying k in fully sorted order: every
// element before k is <= ts[k] and every element after
// is >= ts[k]. The three-way partition stays linear on
// runs of equal values; pivots come from a local xorshift
// PRNG so adversarial (e.g. pre-sorted) input remains
// expected O(n) per call.
func quickSelect(ts []int64, lo, hi, k int, rng *uint64) {
	for hi-lo > 1 {
		x := *rng
		x ^= x << 13
		x ^= x >> 7
		x ^= x << 17
		*rng = x
		pivot := ts[lo+int(x%uint64(hi-lo))]

		// Dutch national flag partition:
		// [lo,l) < pivot, [l,r) == pivot, [r,hi) > pivot.
		l, r, i := lo, hi, lo
		for i < r {
			switch {
			case ts[i] < pivot:
				ts[l], ts[i] = ts[i], ts[l]
				l++
				i++
			case ts[i] > pivot:
				r--
				ts[r], ts[i] = ts[i], ts[r]
			default:
				i++
			}
		}

		switch {
		case k < l:
			hi = l
		case k >= r:
			lo = r
		default:
			return
		}
	}
}

// scaleFloor returns x*y/d exactly, using 128-bit math only
// when the product would overflow uint64. It is used for the
// handful of histogram boundaries; per-sample work inlines
// the same check with a precomputed threshold.
func scaleFloor(x, y, d uint64) uint64 {
	if y == 0 || x <= math.MaxUint64/y {
		return x * y / d
	}
	hi, lo := bits.Mul64(x, y)
	q, _ := bits.Div64(hi, lo, d)
	return q
}

// buildHistogram labels the pre-tallied bins. Bins are the
// b equal-width intervals partitioning [Min, Max]; the Max
// value always falls in the final bin. Boundaries use the
// same proportional integer math as the tally, so scaling
// every sample by any positive integer leaves every bin
// count and every boundary unchanged.
func buildHistogram(minV, maxV, span int64, b int, counts []uint64) (*Histogram, time.Duration) {
	// Interval is the time range / n bins, kept as
	// a Duration for the unchanged HistogramBinSize
	// output; a zero interval (all samples within b
	// nanoseconds of each other) is raised to 1ns.
	interval := time.Duration(span) / time.Duration(b)
	if interval == 0 {
		interval = time.Nanosecond
	}

	const res = time.Microsecond
	hgram := make(Histogram, b)
	bb := uint64(b)
	for i := range hgram {
		var binLow, binHigh int64
		if span == 0 {
			binLow, binHigh = minV, maxV
		} else {
			if i == 0 {
				binLow = minV
			} else {
				binLow = minV + int64(scaleFloor(uint64(span), uint64(i), bb))
			}
			if i == b-1 {
				binHigh = maxV
			} else {
				binHigh = minV + int64(scaleFloor(uint64(span), uint64(i+1), bb))
			}
		}

		label := fmt.Sprintf("%s - %s",
			time.Duration(binLow)/res*res,
			time.Duration(binHigh)/res*res)
		hgram[i] = map[string]uint64{label: counts[i]}
	}

	return &hgram, interval
}
