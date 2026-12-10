package gohistogram

// Copyright (c) 2013 VividCortex, Inc. All rights reserved.
// Please see the LICENSE file for applicable license terms.

import "fmt"

// A WeightedHistogram implements Histogram. A WeightedHistogram has bins that
// have values which are exponentially weighted moving averages. This allows
// you keep inserting large amounts of data into the histogram and approximate
// quantiles with recency factored in.
type WeightedHistogram struct {
	sketch *qSketch
	alpha  float64
}

// NewWeightedHistogram returns a new WeightedHistogram sized for n bins with a
// decay factor of alpha.
//
// The bin count is a hint for how much memory to reserve up front; accuracy is
// governed by an internal rank-error bound, so any positive n gives the same
// approximation guarantees.
//
// Alpha should be set to 2 / (N+1), where N represents the average age of the
// moving window. For example, a 60-second window with an average age of 30
// seconds would yield an alpha of 0.064516129.
//
// When alpha is 1 the histogram does not decay and has the same accuracy as
// NumericHistogram.
func NewWeightedHistogram(n int, alpha float64) *WeightedHistogram {
	return &WeightedHistogram{sketch: newQSketch(n, alpha), alpha: alpha}
}

func (h *WeightedHistogram) Add(n float64) {
	h.sketch.add(n)
}

func (h *WeightedHistogram) Quantile(q float64) float64 {
	return h.sketch.quantile(q)
}

// CDF returns the value of the cumulative distribution function at x.
func (h *WeightedHistogram) CDF(x float64) float64 {
	return h.sketch.cdf(x)
}

// Mean returns the sample mean of the distribution.
func (h *WeightedHistogram) Mean() float64 {
	return h.sketch.meanValue()
}

// Variance returns the variance of the distribution.
func (h *WeightedHistogram) Variance() float64 {
	return h.sketch.varianceValue()
}

// Count returns the (possibly decayed) total weight of the samples added.
func (h *WeightedHistogram) Count() float64 {
	return h.sketch.totalMass()
}

// String returns a string representation of the histogram, which is useful
// for printing to a terminal.
func (h *WeightedHistogram) String() (str string) {
	str += fmt.Sprintln("Total:", h.sketch.totalMass())
	total := h.sketch.totalMass()
	for i := range h.sketch.entries {
		var bar string
		if total > 0 {
			for j := 0; j < int(h.sketch.entries[i].gn/total*200); j++ {
				bar += "."
			}
		}
		str += fmt.Sprintln(h.sketch.entries[i].value, "\t", bar)
	}
	return
}
