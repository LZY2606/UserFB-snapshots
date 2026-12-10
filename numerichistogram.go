package gohistogram

// Copyright (c) 2013 VividCortex, Inc. All rights reserved.
// Please see the LICENSE file for applicable license terms.

import (
	"fmt"
)

// NumericHistogram is a streaming histogram that approximates quantiles and
// the cumulative distribution without storing every sample.
//
// The implementation is a deterministic rank-error-bounded quantile summary
// (see sketch.go). Its answers do not depend on the order in which samples
// arrive, duplicate values are preserved exactly, and results scale exactly
// when the input is multiplied by a power of two.
type NumericHistogram struct {
	sketch *qSketch
}

// NewHistogram returns a new NumericHistogram sized for n bins.
//
// The bin count is a hint for how much memory to reserve up front; accuracy
// is governed by an internal rank-error bound, so any positive n gives the
// same approximation guarantees. Somewhere between 20 and 80 is a
// reasonable default.
func NewHistogram(n int) *NumericHistogram {
	return &NumericHistogram{sketch: newQSketch(n, 1)}
}

func (h *NumericHistogram) Add(n float64) {
	h.sketch.add(n)
}

func (h *NumericHistogram) Quantile(q float64) float64 {
	return h.sketch.quantile(q)
}

// CDF returns the value of the cumulative distribution function at x.
func (h *NumericHistogram) CDF(x float64) float64 {
	return h.sketch.cdf(x)
}

// Mean returns the sample mean of the distribution.
func (h *NumericHistogram) Mean() float64 {
	return h.sketch.meanValue()
}

// Variance returns the variance of the distribution.
func (h *NumericHistogram) Variance() float64 {
	return h.sketch.varianceValue()
}

// Count returns the number of samples added.
func (h *NumericHistogram) Count() float64 {
	return h.sketch.countValue()
}

// String returns a string representation of the histogram, which is useful
// for printing to a terminal.
func (h *NumericHistogram) String() (str string) {
	str += fmt.Sprintln("Total:", h.sketch.countValue())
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
