package weightedrand

import (
	"math"
	"math/rand/v2"
	"slices"
	"testing"
)

// TestAliasTableSum verifies that every alias-table bucket's implied mass
// (prob[i] + (1-prob[i])) and the weighted contributions to each choice are
// consistent: sum over buckets of prob[matching choice] plus alias contributions
// equals each choice's exact share. This catches normalization drift at the
// extremes where float64 precision is strained.
func TestAliasTableSum(t *testing.T) {
	cases := [][]uint64{
		{math.MaxUint64 / 4, math.MaxUint64 / 4, 1},
		{math.MaxUint64 / 3, 1, 1, 1},
		{math.MaxUint64/2 - 100, math.MaxUint64/2 - 100, 199},
		{1, 1, 1, math.MaxUint64 - 10},
	}
	for _, weights := range cases {
		cs := make([]Choice[int, uint64], len(weights))
		for i, w := range weights {
			cs[i] = NewChoice(i, w)
		}
		// The table indexes choices in ascending weight order (the sort
		// NewChooser applies), so compute expectations from the sorted copy.
		sorted := slices.Clone(weights)
		slices.Sort(sorted)
		base := 0
		var total float64
		for _, w := range sorted {
			if w == 0 {
				base++
			} else {
				total += float64(w)
			}
		}
		active := len(sorted) - base

		c, err := NewChooser(cs...)
		if err != nil {
			t.Fatalf("weights %v: %v", weights, err)
		}
		credited := make([]float64, len(sorted))
		for i := range c.prob {
			p := c.prob[i]
			if p < 0 || p > 1 {
				t.Errorf("weights %v: bucket %d prob %v out of range", weights, i, p)
			}
			credited[i] += p
			a := int(c.alias[i])
			if a < 0 || a >= len(c.prob) {
				t.Errorf("weights %v: bucket %d alias %d out of range", weights, i, a)
			}
			credited[a] += 1 - p
		}
		// Each bucket contributes one quota; the total mass must be active quotas.
		var sum float64
		for _, v := range credited {
			sum += v
		}
		if math.Abs(sum-float64(active)) > 1e-6*float64(active) {
			t.Errorf("weights %v: total credited %v, want %d", weights, sum, active)
		}
		for i, w := range sorted {
			if i < base {
				if credited[i] != 0 {
					t.Errorf("weights %v: non-positive choice %d credited %v", weights, i, credited[i])
				}
				continue
			}
			want := float64(active) * float64(w) / float64(total)
			if math.Abs(credited[i]-want) > 1e-5*want+1e-9 {
				t.Errorf("weights %v: choice %d credited %v, want %v", weights, i, credited[i], want)
			}
		}
	}
}

// TestPickStressWeirdWeights runs Picks over many unusual weight combinations,
// checking that no zero/negative choice is ever returned and that no panic
// occurs, for a spread of integer types.
func TestPickStressWeirdWeights(t *testing.T) {
	for iter := 0; iter < 200; iter++ {
		n := 1 + rand.IntN(50)
		cs := make([]Choice[int, int64], n)
		hasPositive := false
		for i := range cs {
			// Mix zeros, negatives, and varied magnitudes.
			var w int64
			switch rand.IntN(4) {
			case 0:
				w = 0
			case 1:
				w = -int64(rand.IntN(100))
			case 2:
				w = int64(rand.IntN(1000))
			default:
				w = int64(rand.IntN(1 << 40))
			}
			if w > 0 {
				hasPositive = true
			}
			cs[i] = NewChoice(i, w)
		}
		if !hasPositive {
			continue
		}
		valid := make(map[int]int64, n)
		for i, c := range cs {
			if c.Weight > 0 {
				valid[i] = c.Weight
			}
		}
		c, err := NewChooser(cs...)
		if err != nil {
			t.Fatalf("iter %d weights: %v", iter, err)
		}
		for range 1000 {
			got := c.Pick()
			if _, ok := valid[got]; !ok {
				t.Fatalf("iter %d: picked invalid choice %d (weight %d)", iter, got, cs[got].Weight)
			}
		}
	}
}
