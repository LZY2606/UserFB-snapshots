// Package weightedrand contains a performant data structure and algorithm used
// to randomly select an element from some kind of list, where the chances of
// each element to be selected not being equal, but defined by relative
// "weights" (or probabilities). This is called weighted random selection.
//
// This package builds a presorted alias table (Walker's alias method), allowing
// repeated selections from the same set to be constant-time regardless of the
// number of choices.
package weightedrand

import (
	"cmp"
	"errors"
	"math"
	"math/rand/v2"
	"slices"
)

// Choice is a generic wrapper that can be used to add weights for any item.
type Choice[T any, W integer] struct {
	Item   T
	Weight W
}

type integer interface {
	~int | ~int8 | ~int16 | ~int32 | ~int64 | ~uint | ~uint8 | ~uint16 | ~uint32 | ~uint64 | ~uintptr
}

// NewChoice creates a new Choice with specified item and weight.
func NewChoice[T any, W integer](item T, weight W) Choice[T, W] {
	return Choice[T, W]{Item: item, Weight: weight}
}

// A Chooser caches many possible Choices in a structure designed to improve
// performance on repeated calls for weighted random selection.
//
// Only choices with a strictly positive weight take part in the table. Since
// choices are sorted ascending by weight, they occupy the contiguous range
// data[base:]. Each of them corresponds to one bucket of equal size. Bucket i
// holds choice base+i with probability prob[i], and otherwise falls through to
// choice base+alias[i]. Every bucket therefore has exactly the same total mass,
// and each choice receives a share proportional to its weight.
type Chooser[T any, W integer] struct {
	data  []Choice[T, W]
	base  int       // first index in data that has a positive weight
	prob  []float64 // prob[i] is the chance that bucket i yields data[base+i], in [0,1]
	alias []uint32  // alias[i] is the fallback bucket for the rest of bucket i
}

// aliasNone marks the end of a bucket list during construction.
const aliasNone = ^uint32(0)

// NewChooser initializes a new Chooser for picking from the provided choices.
func NewChooser[T any, W integer](choices ...Choice[T, W]) (*Chooser[T, W], error) {
	slices.SortFunc(choices, func(a, b Choice[T, W]) int {
		return cmp.Compare(a.Weight, b.Weight)
	})

	var runningTotal uint64
	base := 0
	for i, c := range choices {
		if c.Weight <= 0 {
			// Ignore negative and zero weights, which can never be picked.
			// They sort first, so positives form a contiguous tail.
			base = i + 1
			continue
		}

		weight := uint64(c.Weight) // convert weight to uint64 for internal counter usage
		if (math.MaxUint64 - runningTotal) <= weight {
			return nil, errWeightOverflow
		}
		runningTotal += weight
	}

	if runningTotal < 1 {
		return nil, errNoValidChoices
	}

	active := len(choices) - base
	prob := make([]float64, active)
	alias := make([]uint32, active)

	// Each bucket is normalized to the same quota. Buckets initially holding
	// less than a quota are "small"; the rest are "large". The construction
	// repeatedly fills a small bucket to the quota by borrowing from a large
	// one, exactly conserving total weight.
	quota := float64(runningTotal) / float64(active)

	var small, large uint32 = aliasNone, aliasNone
	for i, c := range choices[base:] {
		prob[i] = float64(c.Weight)
		if prob[i] < quota {
			alias[i] = small
			small = uint32(i)
		} else {
			alias[i] = large
			large = uint32(i)
		}
	}

	// Bucket lists are stored intrusively in the alias array, so construction
	// needs no additional memory beyond the final table.
	for small != aliasNone && large != aliasNone {
		i := small
		small = alias[i]

		j := large
		large = alias[j]

		wi := prob[i]
		prob[i] = wi / quota
		alias[i] = j

		prob[j] -= quota - wi
		if prob[j] < quota {
			alias[j] = small
			small = j
		} else {
			alias[j] = large
			large = j
		}
	}

	// Any remaining buckets hold (up to rounding) exactly one quota of weight.
	for small != aliasNone {
		i := small
		small = alias[i]
		prob[i] = 1
		alias[i] = i
	}
	for large != aliasNone {
		i := large
		large = alias[i]
		prob[i] = 1
		alias[i] = i
	}

	return &Chooser[T, W]{data: choices, base: base, prob: prob, alias: alias}, nil
}

// Possible errors returned by NewChooser, preventing the creation of a Chooser
// with unsafe runtime states.
var (
	// If the sum of provided Choice weights exceed the maximum integer value
	// for the current platform (e.g. math.MaxInt32 or math.MaxInt64), then
	// the internal running total will overflow, resulting in an imbalanced
	// distribution generating improper results.
	errWeightOverflow = errors.New("sum of Choice Weights exceeds max int")
	// If there are no Choices available to the Chooser with a weight >= 1,
	// there are no valid choices and Pick would produce a runtime panic.
	errNoValidChoices = errors.New("zero Choices with Weight >= 1")
)

// Pick returns a single weighted random Choice.Item from the Chooser.
//
// Utilizes global rand as the source of randomness, which is safe for
// concurrent usage.
func (c Chooser[T, W]) Pick() T {
	return c.pick(rand.Uint64(), rand.Uint64())
}

// PickWith returns a single weighted random Choice.Item from the Chooser,
// utilizing the provided *rand.Rand source rs for randomness.
func (c Chooser[T, W]) PickWith(rs *rand.Rand) T {
	return c.pick(rs.Uint64(), rs.Uint64())
}

// pick selects a bucket uniformly, then decides whether to return that bucket's
// own choice or its alias. The two draws are kept separate so the bucket choice
// and the alias decision are independent.
func (c Chooser[T, W]) pick(bucket, sample uint64) T {
	i := int(bucket % uint64(len(c.prob)))
	pos := c.base + i
	if float64(sample>>11)*0x1p-53 < c.prob[i] {
		return c.data[pos].Item
	}
	return c.data[c.base+int(c.alias[i])].Item
}
