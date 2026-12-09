// Package weightedrand contains a performant data structure and algorithm used
// to randomly select an element from some kind of list, where the chances of
// each element to be selected not being equal, but defined by relative
// "weights" (or probabilities). This is called weighted random selection.
//
// This package creates a presorted cache optimized for binary search, allowing
// for repeated selections from the same set to be significantly faster,
// especially for large data sets.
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
type Chooser[T any, W integer] struct {
	data   []Choice[T, W]
	totals []uint64
	max    uint64
	index  []int   // index[b] is the first position that can hold a value in bucket b
	step   float64 // width of one index bucket, in units of total weight
}

// indexBuckets is the number of buckets in the lookup index which narrows the
// search range used by Pick.
const indexBuckets = 256

// NewChooser initializes a new Chooser for picking from the provided choices.
func NewChooser[T any, W integer](choices ...Choice[T, W]) (*Chooser[T, W], error) {
	slices.SortFunc(choices, func(a, b Choice[T, W]) int {
		return cmp.Compare(a.Weight, b.Weight)
	})

	totals := make([]uint64, len(choices))
	var runningTotal uint64
	for i, c := range choices {
		if c.Weight < 0 {
			continue // ignore negative weights, can never be picked
		}

		weight := uint64(c.Weight) // convert weight to uint64 for internal counter usage
		if (math.MaxUint64 - runningTotal) <= weight {
			return nil, errWeightOverflow
		}
		runningTotal += weight
		totals[i] = runningTotal
	}

	if runningTotal < 1 {
		return nil, errNoValidChoices
	}

	step := float64(runningTotal) / indexBuckets
	index := make([]int, indexBuckets)
	j := 0
	for b := range index {
		lo := uint64(float64(b)*step) + 1
		for totals[j] < lo {
			j++
		}
		index[b] = j
	}

	return &Chooser[T, W]{data: choices, totals: totals, max: runningTotal, index: index, step: step}, nil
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
	return c.pick(rand.Uint64())
}

// PickWith returns a single weighted random Choice.Item from the Chooser,
// utilizing the provided *rand.Rand source rs for randomness.
func (c Chooser[T, W]) PickWith(rs *rand.Rand) T {
	return c.pick(rs.Uint64())
}

func (c Chooser[T, W]) pick(u uint64) T {
	r := u%c.max + 1
	b := int(float64(r) / c.step)
	if b >= indexBuckets {
		b = indexBuckets - 1
	}
	i := c.index[b]
	for c.totals[i] < r {
		i++
	}
	return c.data[i].Item
}
