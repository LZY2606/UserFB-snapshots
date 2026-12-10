// Copyright 2026 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

import "math"

// exactTiePMF computes the exact probability mass function of the
// Mann-Whitney U statistic in the presence of ties by enumerating, via
// dynamic programming, every allocation of the pooled observations to
// the two samples.
//
// The returned slice is indexed by 2*U (so index k holds Pr[2U == k])
// and is wide enough for any partial DP state (its length is
// sum(t)^2/2+1; the final (n1,n2) distribution only uses indices up to
// 2*n1*n2). Each tie group t[i] is the number of pooled observations
// sharing the i'th distinct value, in ascending order; sum(t) == n1+n2.
//
// For a tie group of size ti, if u of its observations are assigned to
// the first sample, the transition weight is C(ti, u) (the number of
// ways to choose which labeled observations go to the first sample).
// If prefix is the total size of all lower tie groups and s is the
// number of first-sample observations already assigned to those lower
// groups, then prefix-s lower-group observations belong to the second
// sample. The group contributes
//
//	2*u*(prefix-s) + u*(ti-u)
//
// to 2*U: the first term counts strict wins of the current group's
// first-sample observations over lower second-sample observations
// (doubled because the index is 2U), and the second counts tied pairs
// inside the group (each tie pair contributes 0.5 to U).
//
// This is the same enumeration as udistRef, but the three-dimensional
// (group, sample size, 2U) recurrence is kept in two dense rolling
// matrices instead of a map keyed by (n1, 2U) for every prefix, which
// makes both the running time and the heap allocation count far lower
// for the tie-heavy integer metrics common in benchmark comparisons.
func exactTiePMF(n1, n2 int, t []int) []float64 {
	// The width must bound 2*U for every intermediate DP state, not
	// just the final (n1, n2) design: a partial prefix can label its
	// observations with asymmetric sample counts and accumulate a
	// larger 2U than 2*n1*n2 before later groups are assigned. For
	// any partition of the pooled observations (there are sum(t) of
	// them) into two sides, U <= floor(N^2/4), so 2U <= floor(N^2/2).
	// Using the narrower final-support width let out-of-range indices
	// alias adjacent matrix rows.
	N := sumint(t)
	if N == 0 {
		N = n1 + n2
	}
	W := N*N/2 + 1
	rows := n1 + 1
	size := rows * W

	// Two rolling layers of the DP, stored in one backing array so
	// the whole table is a single heap allocation. cur holds the
	// groups processed so far; nxt is filled for the next group and
	// the two are swapped.
	dp := make([]float64, 2*size)
	cur, nxt := dp[:size], dp[size:]
	cur[0] = 1 // No groups processed, zero first-sample picks, 2U == 0.

	maxT := 0
	for _, ti := range t {
		if ti > maxT {
			maxT = ti
		}
	}
	w := make([]float64, maxT+1) // binomial weights C(ti, u), reused per group

	prefix := 0
	for _, ti := range t {
		tieDPAdvance(cur, nxt, n1, W, prefix, ti, w)
		cur, nxt = nxt, cur
		prefix += ti
	}

	pmf := cur[n1*W : (n1+1)*W]
	normalizePMF(pmf)
	return pmf
}

// tieDPAdvance applies one tie group of size ti to a rolling DP layer.
// cur and nxt are flat matrices with rows n1+1 and width W
// (indexed as [s*W+k]). The scratch slice w must have length at least
// ti+1 and is overwritten with the binomial coefficients C(ti, u).
func tieDPAdvance(cur, nxt []float64, n1, W, prefix, ti int, w []float64) {
	clear(nxt)

	// Binomial coefficients C(ti, u) via the recurrence
	// C(ti, u+1) = C(ti, u) * (ti-u) / (u+1).
	w[0] = 1
	for u := 1; u <= ti; u++ {
		w[u] = w[u-1] * float64(ti-u+1) / float64(u)
	}

	for s := 0; s <= n1; s++ {
		maxU := ti
		if rem := n1 - s; rem < maxU {
			maxU = rem
		}
		curBase := s * W
		for k := 0; k < W; k++ {
			v := cur[curBase+k]
			if v == 0 {
				continue
			}
			for u := 0; u <= maxU; u++ {
				deltaTwoU := u * (2*(prefix-s) + ti - u)
				nk := k + deltaTwoU
				nxt[(s+u)*W+nk] += v * w[u]
			}
		}
	}
}

// normalizePMF divides a raw count/weight row by its total so that it
// becomes a probability mass function summing to 1.
func normalizePMF(pmf []float64) {
	total := 0.0
	for _, p := range pmf {
		total += p
	}
	if total != 0 && total != 1 {
		inv := 1 / total
		for i := range pmf {
			pmf[i] *= inv
		}
	}
}

// tieExactPFromSorted computes the exact one- and two-sided p-values
// for tied samples s1 and s2 that are already sorted. twoU1 is the
// exact 2*U statistic of s1 against s2 (an integer because midranks
// are multiples of 0.5).
//
// This fused entry point walks the tie groups directly from the sorted
// inputs and runs the dense DP without materializing the tie vector,
// keeping the per-call allocation count minimal for the CI batch path.
func tieExactPFromSorted(s1, s2 []float64, twoU1 int, alt LocationHypothesis) float64 {
	n1, n2 := len(s1), len(s2)
	N := n1 + n2
	// See exactTiePMF: bound the index by the worst-case partial
	// state over all N pooled observations.
	W := N*N/2 + 1
	rows := n1 + 1
	size := rows * W

	dp := make([]float64, 2*size)
	cur, nxt := dp[:size], dp[size:]
	cur[0] = 1

	// Tie group sizes in the exact test domain are at most n1+n2
	// <= 50, so a stack-sized weight scratch covers every call; the
	// heap fallback keeps this correct for any caller.
	var wbuf [64]float64

	prefix := 0
	i, j := 0, 0
	for i < n1 || j < n2 {
		var v float64
		if j == n2 || (i < n1 && s1[i] <= s2[j]) {
			v = s1[i]
		} else {
			v = s2[j]
		}

		ni, nj := i, j
		for ni < n1 && s1[ni] == v {
			ni++
		}
		for nj < n2 && s2[nj] == v {
			nj++
		}
		ti := (ni - i) + (nj - j)

		var w []float64
		if ti < len(wbuf) {
			w = wbuf[:ti+1]
		} else {
			w = make([]float64, ti+1)
		}
		tieDPAdvance(cur, nxt, n1, W, prefix, ti, w)
		cur, nxt = nxt, cur
		prefix += ti
		i, j = ni, nj
	}

	pmf := cur[n1*W : (n1+1)*W]
	normalizePMF(pmf)

	k := twoU1
	switch {
	case k < 0:
		k = 0
	case k >= W:
		k = W - 1
	}

	// cdfBefore = Pr[2U < k] and cdfObs = Pr[2U <= k]. Index k is
	// the observed statistic, so the inclusive tails are exactly
	// the probabilities obtained by enumerating all groupings.
	cdfBefore := 0.0
	for q := 0; q < k; q++ {
		cdfBefore += pmf[q]
	}
	cdfObs := cdfBefore + pmf[k]
	pGreater := 1 - cdfBefore

	var p float64
	switch alt {
	case LocationLess:
		p = cdfObs
	case LocationGreater:
		p = pGreater
	case LocationDiffers:
		// Double the smaller inclusive tail. Capping at 1 is
		// necessary because discrete atoms make 2*min(tail)
		// exceed 1 near the center (and with ties the
		// orientation-specific distribution is not symmetric
		// when n1 != n2). Expressing both tails through the
		// same enumeration makes this invariant to swapping the
		// samples.
		p = math.Min(1, 2*math.Min(cdfObs, pGreater))
	default:
		// Unknown hypothesis: preserve the historical behavior of
		// leaving p at its zero value.
		return 0
	}
	if p < 0 {
		return 0
	}
	if p > 1 {
		return 1
	}
	return p
}

// tieCDFTwo returns Pr[2U <= k] for the exact tie distribution with
// tie vector t and first sample size n1. k is clamped to the support
// index range.
func tieCDFTwo(n1, n2 int, t []int, k int) float64 {
	pmf := exactTiePMF(n1, n2, t)
	if k < 0 {
		return 0
	}
	if k >= len(pmf) {
		return 1
	}
	p := 0.0
	for q := 0; q <= k; q++ {
		p += pmf[q]
	}
	return p
}
