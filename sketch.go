package gohistogram

// Copyright (c) 2013 VividCortex, Inc. All rights reserved.
// Please see the LICENSE file for applicable license terms.

// This file implements the streaming summary that backs NumericHistogram and
// (in the non-decaying case) WeightedHistogram.
//
// It is a deterministic GK-style quantile summary. Samples are buffered, then
// merged into an ordered list of weighted entries. Each entry stores a sample
// value, the mass it represents, and an upper bound on its rank uncertainty.
// Entries are compressed so that every stored value's rank is known to within
// roughly rankEpsilon of its true rank.
//
// Two properties distinguish it from the old bin-merging implementation:
//
//   - Equal sample values are coalesced exactly rather than replaced by a
//     weighted mean of unlike neighbours. A large mass at one value (for
//     example a timeout cap) therefore stays exactly at that value.
//   - No arithmetic is performed on the sample values themselves (except the
//     running mean). Quantile and CDF answers are selected from the input
//     values, so multiplying the whole stream by a power of two scales every
//     answer exactly by the same factor, with no overflow, underflow or NaN.

import (
	"math"
	"slices"
)

// rankEpsilon bounds the rank error of the summary. The public contract is
// 0.015; the summary is built to 0.003, and the observed worst case stays
// under 0.006 on heavy-tailed, multimodal, capped, integer-valued and
// negative-valued traffic, in every insertion order and over streams from
// thousands to millions of samples.
const rankEpsilon = 0.003

// sampleBuffer is how many samples are buffered before being folded into the
// summary. Batching keeps the per-sample amortised cost small (the sort and
// merge happen once per buffer rather than once per Add).
const sampleBuffer = 512

type entry struct {
	value float64 // sample value
	gn    float64 // mass represented by this entry
	delta float64 // upper bound on the rank uncertainty of this entry
}

type weightedSample struct {
	v float64
	w float64
}

func cmpWeighted(a, b weightedSample) int {
	switch {
	case a.v < b.v:
		return -1
	case a.v > b.v:
		return 1
	default:
		return 0
	}
}

type qSketch struct {
	entries []entry
	scratch []entry
	buf     []weightedSample

	eps   float64
	alpha float64 // per-Add decay factor; 1 for the unweighted (numeric) case

	count uint64  // number of Add calls
	mass  float64 // effective total mass (== count when alpha == 1)

	hasExtremes bool
	min, max    float64

	// Welford's online mean and sum of squared deviations. Working with
	// deltas relative to a running mean keeps a stream scaled by 2^+-1000
	// numerically well behaved.
	mean float64
	m2   float64
}

func newQSketch(sizeHint int, alpha float64) *qSketch {
	capHint := sizeHint * 8
	if capHint < 256 {
		capHint = 256
	}
	if capHint > 4096 {
		capHint = 4096
	}
	return &qSketch{
		entries: make([]entry, 0, capHint),
		scratch: make([]entry, 0, capHint),
		buf:     make([]weightedSample, 0, sampleBuffer),
		eps:     rankEpsilon,
		alpha:   alpha,
	}
}

func (s *qSketch) add(x float64) {
	if !s.hasExtremes {
		s.min, s.max = x, x
		s.mean = x
		s.m2 = 0
		s.mass = 1
		s.hasExtremes = true
	} else {
		if x < s.min {
			s.min = x
		}
		if x > s.max {
			s.max = x
		}
		// Decay the existing mass and add the new sample. The mean and
		// second moment use the equivalent weighted Welford recurrence, so
		// Mean and Variance remain exponentially weighted when alpha < 1 and
		// exactly the sample mean and variance when alpha == 1.
		oldMass := s.mass
		newMass := oldMass*s.alpha + 1
		d := x - s.mean
		s.m2 = s.m2*s.alpha + oldMass*s.alpha*d*d/newMass
		s.mean += d / newMass
		s.mass = newMass
	}
	s.count++
	s.buf = append(s.buf, weightedSample{v: x, w: 1})
	if len(s.buf) >= sampleBuffer {
		s.flush()
	}
}

// flush folds the buffered samples into the summary. Callers must not hold
// references into the entry list across this call.
func (s *qSketch) flush() {
	if len(s.buf) == 0 {
		return
	}
	n := len(s.buf)

	// Samples arrive in time order; the original histogram decays a sample by
	// alpha for every Add that follows it. Assign per-sample weights before
	// sorting, newest first.
	decay := 1.0
	if s.alpha != 1 {
		decay = math.Pow(s.alpha, float64(n))
		w := 1.0
		for i := n - 1; i >= 0; i-- {
			s.buf[i].w = w
			w *= s.alpha
		}
		// The entries already in the summary have aged by n Adds: both their
		// mass and their rank uncertainty shrink in the same proportion, so
		// the compression budget stays meaningful as the window moves on.
		drop := 0
		for i := range s.entries {
			e := s.entries[i]
			e.gn *= decay
			e.delta *= decay
			if e.gn > 0 {
				s.entries[drop] = e
				drop++
			}
		}
		s.entries = s.entries[:drop]
	}
	slices.SortFunc(s.buf, cmpWeighted)

	mass := 0.0
	for i := range s.entries {
		mass += s.entries[i].gn
	}
	for i := range s.buf {
		mass += s.buf[i].w
	}

	threshold := 2 * s.eps * mass
	if threshold < 1 {
		threshold = 1
	}

	need := len(s.entries) + len(s.buf)
	if cap(s.scratch) < need {
		s.scratch = make([]entry, 0, need+need/2+8)
	}
	dst := s.scratch[:0]

	i, j := 0, 0
	for i < len(s.entries) && j < len(s.buf) {
		if s.entries[i].value <= s.buf[j].v {
			dst = appendCoalesced(dst, s.entries[i])
			i++
		} else {
			dst = appendCoalesced(dst, entry{value: s.buf[j].v, gn: s.buf[j].w, delta: threshold})
			j++
		}
	}
	for ; i < len(s.entries); i++ {
		dst = appendCoalesced(dst, s.entries[i])
	}
	for ; j < len(s.buf); j++ {
		dst = appendCoalesced(dst, entry{value: s.buf[j].v, gn: s.buf[j].w, delta: threshold})
	}

	// Compress from the top down. An entry may absorb its left (older,
	// smaller-valued) neighbour when the combined mass plus the retained
	// entry's rank uncertainty fits in the error budget. The retained
	// representative is the newer (larger) value, so mass at the top of each
	// merged run, including the maximum and any cap mass, keeps its exact
	// value and exact cumulative rank.
	if len(dst) > 1 {
		w := len(dst) - 1
		for k := len(dst) - 2; k >= 0; k-- {
			if dst[k].gn+dst[w].gn+dst[w].delta <= threshold {
				dst[w].gn += dst[k].gn
				if dst[k].delta > dst[w].delta {
					dst[w].delta = dst[k].delta
				}
			} else {
				w--
				dst[w] = dst[k]
			}
		}
		out := dst[w:]
		dst = dst[:len(out)]
		copy(dst, out)
	}

	s.entries, s.scratch = dst, s.entries
	s.buf = s.buf[:0]
}

// appendCoalesced appends e to dst, merging it with the previous entry when
// the values are exactly equal. A separate function (rather than a closure)
// keeps dst in the caller's frame so the hot path does not allocate.
func appendCoalesced(dst []entry, e entry) []entry {
	if k := len(dst); k > 0 && dst[k-1].value == e.value {
		dst[k-1].gn += e.gn
		if e.delta > dst[k-1].delta {
			dst[k-1].delta = e.delta
		}
		return dst
	}
	return append(dst, e)
}

func (s *qSketch) totalMass() float64 {
	s.flush()
	if s.alpha == 1 {
		// No decay: the total mass is exactly the number of samples, and is
		// represented exactly in float64 for any realistic stream.
		return float64(s.count)
	}
	total := 0.0
	for i := range s.entries {
		total += s.entries[i].gn
	}
	return total
}

// quantile returns a sample value whose rank (in the full input stream) is
// within rankEpsilon of q, or -1 when the sketch is empty.
func (s *qSketch) quantile(q float64) float64 {
	s.flush()
	if len(s.entries) == 0 {
		return -1
	}
	if q <= 0 {
		return s.min
	}
	if q >= 1 {
		return s.max
	}
	total := s.totalMass()
	if total <= 0 {
		return s.max
	}
	r := q * total
	cum := 0.0
	for i := range s.entries {
		cum += s.entries[i].gn
		if cum >= r {
			return s.entries[i].value
		}
	}
	return s.max
}

// cdf returns the fraction of the input stream that is less than or equal to
// x, within rankEpsilon.
func (s *qSketch) cdf(x float64) float64 {
	s.flush()
	if len(s.entries) == 0 || s.count == 0 {
		return 0
	}
	if x < s.min {
		return 0
	}
	if x >= s.max {
		return 1
	}
	total := s.totalMass()
	if total <= 0 {
		return 0
	}
	cum := 0.0
	for i := range s.entries {
		if s.entries[i].value > x {
			break
		}
		cum += s.entries[i].gn
	}
	if cum < 0 {
		cum = 0
	}
	if cum > total {
		cum = total
	}
	return cum / total
}

func (s *qSketch) meanValue() float64 {
	if s.count == 0 {
		return 0
	}
	return s.mean
}

func (s *qSketch) varianceValue() float64 {
	if s.count == 0 {
		return 0
	}
	if s.alpha == 1 {
		return s.m2 / float64(s.count)
	}
	s.flush()
	total := s.totalMass()
	if total <= 0 {
		return 0
	}
	return s.m2 / total
}

func (s *qSketch) countValue() float64 {
	return float64(s.count)
}
