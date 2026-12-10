package onlinestats

// From http://queue.acm.org/detail.cfm?id=2534976
// Note that article has a "backwards" usage of alpha; this code uses the version documented in wikipedia

import "math"

// ExpWeight is an exponentially weighted estimator of the mean and variance
// of a stream of samples.  The mean keeps the classic recurrence
//
//	m_n = alpha*x_n + (1-alpha)*m_{n-1}
//
// so every sample keeps its usual EWMA weight.  The variance is the weighted
// variance of those same weights, with the finite-profile bias correction
// applied: a plain EWMA of squared deviations is biased low (the reported
// variance converges to 2(1-alpha)/(2-alpha) of the true variance for the
// recurrence used here).
//
// All moments are accumulated relative to the first observed value (center).
// This makes the estimator affine-equivariant and keeps the updates free of
// catastrophic cancellation when the inputs carry a large offset (for
// example a unix timestamp added to a small latency measurement).
type ExpWeight struct {
	n     int
	alpha float64

	// center is the first sample; m and vr are tracked in x-center
	// coordinates.
	center float64
	m      float64

	// vr is the exponentially weighted sum of squared deviations around m
	// (the weighted population variance, before bias correction).
	vr float64

	// w2 is the sum of squared weights of the current geometric weight
	// profile; 1-w2 is the expectation factor missing from vr.
	w2 float64
}

func NewExpWeight(alpha float64) *ExpWeight {
	return &ExpWeight{alpha: alpha}
}

func (e *ExpWeight) Push(x float64) {

	e.n++

	if e.n == 1 {
		// The first sample is its own estimate; its weight is 1.
		e.center = x
		e.m = 0
		e.vr = 0
		e.w2 = 1
		return
	}

	a := e.alpha

	// Work in centered coordinates so that large offsets cannot turn the
	// deviation into a cancellation.  d is the deviation from the previous
	// EW mean; updating m with a*d is algebraically the same recurrence as
	// alpha*y + (1-alpha)*m.
	y := x - e.center
	d := y - e.m
	e.m += a * d

	// Recursive weighted sum of squared deviations around the new mean.
	// Old weights are scaled by (1-a) and the new sample carries weight a;
	// the identity below is the exact update of the weighted SS.
	e.vr = (1-a)*e.vr + a*(1-a)*d*d

	// Sum of squared weights for the current profile:
	// w_{n,n} = a, w_{n,i} = (1-a)*w_{n-1,i}.
	e.w2 = a*a + (1-a)*(1-a)*e.w2
}

func (e *ExpWeight) Len() int {
	return e.n
}

func (e *ExpWeight) Mean() float64 {
	return e.center + e.m
}

func (e *ExpWeight) Var() float64 {

	if e.n <= 1 {
		return 0
	}

	// E[vr] = sigma^2 * (1 - w2) for iid samples, so undo that factor.
	denom := 1 - e.w2
	if denom <= 0 {
		// Degenerate smoothing coefficients (alpha == 0 or 1) leave a
		// single effective observation: the variance is zero.
		return 0
	}

	v := e.vr / denom
	if !(v >= 0) || math.IsInf(v, 0) {
		// Never report a negative or non-finite variance.
		return 0
	}
	return v
}

func (e *ExpWeight) Stddev() float64 {
	return math.Sqrt(e.Var())
}
