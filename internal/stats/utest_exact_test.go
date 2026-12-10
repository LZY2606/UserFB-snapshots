// Copyright 2026 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

import (
	"math"
	"math/rand"
	"testing"
)

// c01257EnumDist enumerates every grouping of the N pooled labeled
// observations into a first sample of size n1 and a second sample of
// size N-n1. It returns counts indexed by 2*U (a strict pair win adds
// 2 to 2U and a tied pair adds 1) and the count of groupings.
//
// This is the brute-force oracle required by the task: the exact
// p-values must agree with the probabilities of these groupings.
func c01257EnumDist(vals []float64, n1 int) (counts []int64, total int64) {
	N := len(vals)
	counts = make([]int64, N*N/2+1)
	chosen := make([]int, 0, n1)
	inSet := make([]bool, N)

	var rec func(start, picked int)
	rec = func(start, picked int) {
		if picked == n1 {
			twoU := 0
			for _, i := range chosen {
				for j := 0; j < N; j++ {
					if inSet[j] {
						continue
					}
					if vals[i] > vals[j] {
						twoU += 2
					} else if vals[i] == vals[j] {
						twoU++
					}
				}
			}
			counts[twoU]++
			total++
			return
		}
		need := n1 - picked
		for i := start; i <= N-need; i++ {
			chosen = append(chosen, i)
			inSet[i] = true
			rec(i+1, picked+1)
			inSet[i] = false
			chosen = chosen[:len(chosen)-1]
		}
	}
	rec(0, 0)
	return
}

// c01257ObsTwoU computes 2*U for the partition where x1 occupies the
// first n1 positions of the pooled slice x1 followed by x2.
func c01257ObsTwoU(x1, x2 []float64) int {
	twoU := 0
	for _, a := range x1 {
		for _, b := range x2 {
			if a > b {
				twoU += 2
			} else if a == b {
				twoU++
			}
		}
	}
	return twoU
}

// c01257RelClose reports whether got and want agree to relative
// tolerance tol (absolute tolerance 1e-12 for values near zero).
func c01257RelClose(got, want, tol float64) bool {
	d := math.Abs(got - want)
	if want == 0 {
		return d <= 1e-12
	}
	return d/math.Abs(want) <= tol
}

// TestC01257ExactPMatchesEnumeration checks the one-sided exact
// p-values against exhaustive grouping for many small tied and untied
// samples, in both sample orders and for all alternatives.
func TestC01257ExactPMatchesEnumeration(t *testing.T) {
	r := rand.New(rand.NewSource(0xc01257))
	for trial := 0; trial < 160; trial++ {
		n1 := 1 + r.Intn(8)
		n2 := 1 + r.Intn(8)
		levels := 1 + r.Intn(4) // few distinct integer values -> many ties
		x1 := make([]float64, n1)
		x2 := make([]float64, n2)
		for i := range x1 {
			x1[i] = float64(r.Intn(levels))
		}
		for i := range x2 {
			x2[i] = float64(r.Intn(levels))
		}
		c01257CheckOrientation(t, x1, x2)
		c01257CheckOrientation(t, x2, x1)
	}

	// Targeted tie shapes, including the K==2 base case that the old
	// map-based engine got wrong below its minimum support.
	cases := [][2][]float64{
		{{40, 40, 40, 40, 41, 41}, {40, 40, 40, 41, 41}},                 // EncodeIndex
		{{40, 41, 41, 41, 41, 40, 40, 41, 40}, {41, 41, 41, 42, 41, 42}}, // DecodeRecords
		{{43, 42, 40, 42, 40, 43, 40, 40, 42, 41}, {43, 43, 42, 43, 42}}, // MergeSegments
		{{2, 1, 3, 5}, {1, 1, 1, 1, 1}},
	}
	for _, c := range cases {
		c01257CheckOrientation(t, c[0], c[1])
		c01257CheckOrientation(t, c[1], c[0])
	}
}

func c01257CheckOrientation(t *testing.T, x1, x2 []float64) {
	t.Helper()
	// All-equal input is rejected with ErrSamplesEqual, which is
	// covered separately.
	if _, err := MannWhitneyUTest(x1, x2, LocationLess); err == ErrSamplesEqual {
		return
	}
	pool := append(append([]float64{}, x1...), x2...)
	n1 := len(x1)
	counts, total := c01257EnumDist(pool, n1)
	kobs := c01257ObsTwoU(x1, x2)

	var cdfLe, cdfGe int64
	for k, c := range counts {
		if k <= kobs {
			cdfLe += c
		}
		if k >= kobs {
			cdfGe += c
		}
	}
	wantLess := float64(cdfLe) / float64(total)
	wantGreater := float64(cdfGe) / float64(total)

	gotLess, err := MannWhitneyUTest(x1, x2, LocationLess)
	if err != nil {
		t.Fatalf("Less(%v,%v): %v", x1, x2, err)
	}
	gotGreater, err := MannWhitneyUTest(x1, x2, LocationGreater)
	if err != nil {
		t.Fatalf("Greater(%v,%v): %v", x1, x2, err)
	}
	if !c01257RelClose(gotLess.P, wantLess, 1e-9) {
		t.Errorf("Less x1=%v x2=%v kobs=%d: got %.17g want %.17g (rel %.3g)",
			x1, x2, kobs, gotLess.P, wantLess, math.Abs(gotLess.P-wantLess)/wantLess)
	}
	if !c01257RelClose(gotGreater.P, wantGreater, 1e-9) {
		t.Errorf("Greater x1=%v x2=%v kobs=%d: got %.17g want %.17g (rel %.3g)",
			x1, x2, kobs, gotGreater.P, wantGreater, math.Abs(gotGreater.P-wantGreater)/wantGreater)
	}
	// The reported U must be the exact midrank statistic.
	if gotLess.U != float64(kobs)/2 {
		t.Errorf("U x1=%v x2=%v: got %v want %v", x1, x2, gotLess.U, float64(kobs)/2)
	}
}

// TestC01257UDistMatchesEnumeration checks the exported UDist CDF and
// PMF at every half-integer U against brute-force grouping for random
// tie vectors, including two-group vectors.
func TestC01257UDistMatchesEnumeration(t *testing.T) {
	r := rand.New(rand.NewSource(0xc01258))
	for trial := 0; trial < 200; trial++ {
		K := 1 + r.Intn(6)
		tie := make([]int, K)
		N := 0
		hasTie := false
		for i := range tie {
			tie[i] = 1 + r.Intn(5)
			N += tie[i]
			if tie[i] > 1 {
				hasTie = true
			}
		}
		if K == 1 || !hasTie {
			continue // all equal, or no ties: handled by the no-tie check below
		}
		n1 := 1 + r.Intn(N-1)

		// Build pooled values whose distinct levels are the tie
		// groups in order.
		vals := make([]float64, N)
		pos := 0
		for g, tt := range tie {
			for k := 0; k < tt; k++ {
				vals[pos] = float64(g)
				pos++
			}
		}
		counts, total := c01257EnumDist(vals, n1)
		dist := UDist{N1: n1, N2: N - n1, T: tie}

		maxK := 2 * n1 * (N - n1)
		var cum int64
		for k := 0; k <= maxK; k++ {
			cum += counts[k]
			U := float64(k) / 2
			wantPMF := float64(counts[k]) / float64(total)
			wantCDF := float64(cum) / float64(total)
			gotPMF := dist.PMF(U)
			gotCDF := dist.CDF(U)
			if !c01257RelClose(gotPMF, wantPMF, 1e-9) {
				t.Errorf("PMF t=%v n1=%d U=%.1f: got %.17g want %.17g", tie, n1, U, gotPMF, wantPMF)
			}
			if !c01257RelClose(gotCDF, wantCDF, 1e-9) {
				t.Errorf("CDF t=%v n1=%d U=%.1f: got %.17g want %.17g", tie, n1, U, gotCDF, wantCDF)
			}
		}
	}

	// Explicit K==2 regressions (the old map base case mishandled
	// thresholds below the minimum attainable 2U).
	for _, c := range []struct {
		n1 int
		t  []int
	}{
		{6, []int{7, 4}},
		{5, []int{7, 4}},
		{10, []int{4, 1, 5, 5}},
		{2, []int{3, 3}},
		{1, []int{10, 1}},
		{1, []int{1, 10}},
		{1, []int{2, 1}},
		{1, []int{1, 2}},
	} {
		N := sumint(c.t)
		vals := make([]float64, N)
		pos := 0
		for g, tt := range c.t {
			for k := 0; k < tt; k++ {
				vals[pos] = float64(g)
				pos++
			}
		}
		counts, total := c01257EnumDist(vals, c.n1)
		dist := UDist{N1: c.n1, N2: N - c.n1, T: c.t}
		for k := 0; k < len(counts); k++ {
			U := float64(k) / 2
			want := float64(counts[k]) / float64(total)
			if got := dist.PMF(U); !c01257RelClose(got, want, 1e-9) {
				t.Errorf("PMF t=%v n1=%d k=%d: got %.17g want %.17g", c.t, c.n1, k, got, want)
			}
		}
	}

	// No-tie UDist (T nil) is integer-valued and must keep its
	// existing fast algorithm and values, checked against enumeration
	// at every integer U.
	for n1 := 1; n1 <= 6; n1++ {
		for n2 := 1; n2 <= 6; n2++ {
			N := n1 + n2
			vals := make([]float64, N)
			for i := range vals {
				vals[i] = float64(i)
			}
			counts, total := c01257EnumDist(vals, n1)
			dist := UDist{N1: n1, N2: n2}
			var cum int64
			for U := 0; U <= n1*n2; U++ {
				cum += counts[2*U]
				wantPMF := float64(counts[2*U]) / float64(total)
				wantCDF := float64(cum) / float64(total)
				if got := dist.PMF(float64(U)); !c01257RelClose(got, wantPMF, 1e-9) {
					t.Errorf("no-tie PMF n1=%d n2=%d U=%d: got %.17g want %.17g", n1, n2, U, got, wantPMF)
				}
				if got := dist.CDF(float64(U)); !c01257RelClose(got, wantCDF, 1e-9) {
					t.Errorf("no-tie CDF n1=%d n2=%d U=%d: got %.17g want %.17g", n1, n2, U, got, wantCDF)
				}
			}
		}
	}
}

// TestC01257TwoSidedProperties checks the two-sided p-value bounds,
// swap invariance, and affine invariance on the incident datasets and
// on random tied data.
func TestC01257TwoSidedProperties(t *testing.T) {
	encodeOld := []float64{41, 40, 40, 40, 40, 41}
	encodeNew := []float64{41, 41, 40, 40, 40}
	decodeOld := []float64{40, 41, 41, 41, 41, 40, 40, 41, 40}
	decodeNew := []float64{41, 41, 41, 42, 41, 42}
	mergeOld := []float64{43, 42, 40, 42, 40, 43, 40, 40, 42, 41}
	mergeNew := []float64{43, 43, 42, 43, 42}

	pairs := [][2][]float64{
		{encodeOld, encodeNew},
		{decodeOld, decodeNew},
		{mergeOld, mergeNew},
	}
	r := rand.New(rand.NewSource(0xc01259))
	for trial := 0; trial < 60; trial++ {
		n1 := 2 + r.Intn(10)
		n2 := 2 + r.Intn(10)
		levels := 2 + r.Intn(5)
		a := make([]float64, n1)
		b := make([]float64, n2)
		for i := range a {
			a[i] = float64(r.Intn(levels) + 40)
		}
		for i := range b {
			b[i] = float64(r.Intn(levels) + 40)
		}
		pairs = append(pairs, [2][]float64{a, b})
	}

	for idx, p := range pairs {
		a, b := p[0], p[1]
		ra, err := MannWhitneyUTest(a, b, LocationDiffers)
		if err == ErrSamplesEqual {
			continue // random draw happened to make the pooled data constant
		}
		if err != nil {
			t.Fatalf("pair %d: %v", idx, err)
		}
		rb, err := MannWhitneyUTest(b, a, LocationDiffers)
		if err != nil {
			t.Fatalf("swapped pair %d: %v", idx, err)
		}
		if ra.P < 0 || ra.P > 1 || rb.P < 0 || rb.P > 1 {
			t.Errorf("pair %d: p out of range: %v / %v", idx, ra.P, rb.P)
		}
		if math.Abs(ra.P-rb.P) > 1e-12 {
			t.Errorf("pair %d swap not invariant: %.17g vs %.17g", idx, ra.P, rb.P)
		}

		// Affine transform y = scale*x + offset with scale > 0.
		for _, tr := range []struct {
			scale, offset float64
		}{
			{1, 0},
			{48, 0}, // allocs/op -> B/op for the incident data
			{2.5, 3},
			{0.5, -7},
			{1000, 12345},
		} {
			ta := c01257Transform(a, tr.scale, tr.offset)
			tb := c01257Transform(b, tr.scale, tr.offset)
			rt, err := MannWhitneyUTest(ta, tb, LocationDiffers)
			if err != nil {
				t.Fatalf("pair %d transform %+v: %v", idx, tr, err)
			}
			if math.Abs(rt.P-ra.P) > 1e-12 {
				t.Errorf("pair %d transform %+v not invariant: %.17g vs %.17g",
					idx, tr, rt.P, ra.P)
			}
		}

		// All alternatives must stay in [0,1].
		for _, alt := range []LocationHypothesis{LocationLess, LocationDiffers, LocationGreater} {
			r1, err := MannWhitneyUTest(a, b, alt)
			if err != nil {
				t.Fatalf("pair %d alt %d: %v", idx, alt, err)
			}
			if r1.P < 0 || r1.P > 1 || math.IsNaN(r1.P) {
				t.Errorf("pair %d alt %d p out of range: %v", idx, alt, r1.P)
			}
		}
	}

	// Golden corrected values for the three reported CI datasets,
	// identical in both sample orders.
	golden := []struct {
		name                   string
		a, b                   []float64
		plessA, pdiff, pgreatA float64
	}{
		{"DecodeRecords", decodeOld, decodeNew, 126.0 / 5005, 252.0 / 5005, 1.0},
		{"EncodeIndex", encodeOld, encodeNew, 301.0 / 462, 1.0, 371.0 / 462},
		{"MergeSegments", mergeOld, mergeNew, 131.0 / 3003, 262.0 / 3003, 2972.0 / 3003},
	}
	for _, g := range golden {
		rl, err := MannWhitneyUTest(g.a, g.b, LocationLess)
		if err != nil {
			t.Fatalf("%s Less: %v", g.name, err)
		}
		rd, err := MannWhitneyUTest(g.a, g.b, LocationDiffers)
		if err != nil {
			t.Fatalf("%s Differs: %v", g.name, err)
		}
		rg, err := MannWhitneyUTest(g.a, g.b, LocationGreater)
		if err != nil {
			t.Fatalf("%s Greater: %v", g.name, err)
		}
		rdSwap, err := MannWhitneyUTest(g.b, g.a, LocationDiffers)
		if err != nil {
			t.Fatalf("%s swapped Differs: %v", g.name, err)
		}
		if !c01257RelClose(rl.P, g.plessA, 1e-12) {
			t.Errorf("%s Less: got %.17g want %.17g", g.name, rl.P, g.plessA)
		}
		if !c01257RelClose(rd.P, g.pdiff, 1e-12) {
			t.Errorf("%s Differs: got %.17g want %.17g", g.name, rd.P, g.pdiff)
		}
		if !c01257RelClose(rg.P, g.pgreatA, 1e-12) {
			t.Errorf("%s Greater: got %.17g want %.17g", g.name, rg.P, g.pgreatA)
		}
		if math.Abs(rdSwap.P-rd.P) > 1e-12 {
			t.Errorf("%s swap mismatch: %.17g vs %.17g", g.name, rdSwap.P, rd.P)
		}
	}
}

func c01257Transform(x []float64, scale, offset float64) []float64 {
	y := make([]float64, len(x))
	for i, v := range x {
		y[i] = v*scale + offset
	}
	return y
}

// TestC01257ErrorsPreserved checks the documented error values.
func TestC01257ErrorsPreserved(t *testing.T) {
	if _, err := MannWhitneyUTest(nil, []float64{1, 2}, LocationDiffers); err != ErrSampleSize {
		t.Errorf("empty x1: want ErrSampleSize, got %v", err)
	}
	if _, err := MannWhitneyUTest([]float64{1, 2}, nil, LocationDiffers); err != ErrSampleSize {
		t.Errorf("empty x2: want ErrSampleSize, got %v", err)
	}
	if _, err := MannWhitneyUTest([]float64{7, 7, 7}, []float64{7, 7}, LocationDiffers); err != ErrSamplesEqual {
		t.Errorf("all equal: want ErrSamplesEqual, got %v", err)
	}
}

// c01257TieBatch is the CI-shaped workload: twenty comparisons with
// 12..25 samples per side and integer metrics that take only a few
// values, so ties are abundant.
func c01257TieBatch() [][2][]float64 {
	r := rand.New(rand.NewSource(0xc01257b))
	pairs := make([][2][]float64, 20)
	for p := range pairs {
		n1 := 12 + r.Intn(14)
		n2 := 12 + r.Intn(14)
		base := 40 + r.Intn(5)
		levels := 3 + r.Intn(4)
		mk := func(n, shift int) []float64 {
			s := make([]float64, n)
			for i := range s {
				s[i] = float64(base + shift + r.Intn(levels))
			}
			return s
		}
		shift := 0
		if p%3 == 0 {
			shift = 1
		}
		pairs[p] = [2][]float64{mk(n1, 0), mk(n2, shift)}
	}
	return pairs
}

// TestC01257TieBatchAllocs reports the heap allocation count of the
// exact tie path. The dense DP uses three heap allocations per test
// (input copy buffer, DP buffer, result), versus dozens for the old
// map-based memo table; the CI budget is <= 35% of the old count.
func TestC01257TieBatchAllocs(t *testing.T) {
	batch := c01257TieBatch()
	run := func() {
		for _, p := range batch {
			if _, err := MannWhitneyUTest(p[0], p[1], LocationDiffers); err != nil {
				t.Fatal(err)
			}
		}
	}
	run()
	allocs := testing.AllocsPerRun(50, run)
	t.Logf("tie batch: %.1f heap allocations per %d-comparison batch (%.2f per UTest)",
		allocs, len(batch), allocs/float64(len(batch)))
	if perCall := allocs / float64(len(batch)); perCall > 6 {
		t.Errorf("tie path uses %.2f allocations per UTest; expected <= 6 (target <=35%% of old ~10-37)", perCall)
	}
}

func BenchmarkC01257TieBatch(b *testing.B) {
	batch := c01257TieBatch()
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		for _, p := range batch {
			_, _ = MannWhitneyUTest(p[0], p[1], LocationDiffers)
		}
	}
}
