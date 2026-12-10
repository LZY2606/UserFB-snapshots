package onlinestats

import (
	"math"
)

// http://www.drdobbs.com/tools/discontiguous-exponential-averaging/184410671

// DEA is a discontiguous exponential average: old observations decay with
// elapsed time as alpha^(t-t_prev), which makes the weighting independent of
// the scrape interval and therefore robust to jitter and missed scrapes.
//
// The mean keeps the original weighted-sum recurrence and the constructor
// parameters keep their meaning (alpha is the per-second decay base, maxDt
// caps the weight assigned to a single new observation).  The variance is
// the weighted variance of the same weights with the weight-profile bias
// correction applied, and all moments are tracked relative to the first
// sample so that large offsets (epoch timestamps plus small measurements)
// cannot cause cancellation, spurious large standard deviations or NaNs.
type DEA struct {
	sumOfWeights     float64
	sumOfData        float64
	sumOfSquaredData float64

	// sumOfWeightSquares is Q = sum w_i^2 for the weights currently in
	// sumOfWeights; it drives the exact finite-profile variance correction
	// even when every interval has a different decay factor.
	sumOfWeightSquares float64

	// center is the first observed value; sumOfData/sumOfSquaredData are
	// accumulated in x-center coordinates.
	center       float64
	haveCenter   bool
	previousTime float64

	alpha                   float64
	newDataWeightUpperBound float64

	// fracPower[k] = alpha^(k/1000) for k in [0,1000): the millisecond
	// part of alpha^dt for millisecond-precision timestamps.
	fracPower [1000]float64

	// secondPower caches alpha^sec for whole-second interval parts.  The
	// set of whole-second intervals on a scrape stream is tiny (the nominal
	// interval plus a few missed-scrape multiples).
	secondPower [64]secondPowerEntry
}

type secondPowerEntry struct {
	seconds int64
	value   float64
}

func NewDEA(alpha float64, maxDt float64) *DEA {
	d := &DEA{
		alpha:                   alpha,
		newDataWeightUpperBound: 1 - math.Pow(alpha, maxDt),
	}

	// Precompute the millisecond fraction table with one exponent and a
	// recurrence; the per-sample hot path then needs no math.Pow.
	d.fracPower[0] = 1
	milliStep := math.Pow(alpha, 1e-3)
	for k := 1; k < len(d.fracPower); k++ {
		d.fracPower[k] = d.fracPower[k-1] * milliStep
	}

	return d
}

// decayFactor returns alpha^dt.  Timestamps on the metric pipeline are unix
// seconds with millisecond precision, so dt rounds to a whole-millisecond
// interval that decomposes into whole seconds plus a millisecond remainder;
// the result then comes from precomputed tables instead of math.Pow on every
// sample.  Non-positive or non-finite deltas use math.Pow directly, keeping
// the original behavior for those edge cases.
func (ew *DEA) decayFactor(dt float64) float64 {

	if !(dt > 0) || math.IsNaN(dt) || math.IsInf(dt, 0) {
		return math.Pow(ew.alpha, dt)
	}

	dms := int64(dt*1000.0 + 0.5)
	if dms <= 0 {
		return 1
	}

	seconds := dms / 1000
	millis := dms - seconds*1000

	return ew.secondFactor(seconds) * ew.fracPower[millis]
}

func (ew *DEA) secondFactor(seconds int64) float64 {
	idx := uint64(seconds) & uint64(len(ew.secondPower)-1)
	entry := &ew.secondPower[idx]
	if entry.seconds == seconds {
		return entry.value
	}
	value := math.Pow(ew.alpha, float64(seconds))
	entry.seconds = seconds
	entry.value = value
	return value
}

func (ew *DEA) Update(newData float64, t float64) {

	weightReductionFactor := ew.decayFactor(t - ew.previousTime)
	newDataWeight := minf(1-weightReductionFactor, ew.newDataWeightUpperBound)

	if !ew.haveCenter {
		ew.center = newData
		ew.haveCenter = true
	}
	y := newData - ew.center

	ew.sumOfWeights = weightReductionFactor*ew.sumOfWeights + newDataWeight
	ew.sumOfWeightSquares = weightReductionFactor*weightReductionFactor*ew.sumOfWeightSquares + newDataWeight*newDataWeight
	ew.sumOfData = weightReductionFactor*ew.sumOfData + newDataWeight*y
	ew.sumOfSquaredData = weightReductionFactor*ew.sumOfSquaredData + newDataWeight*y*y

	ew.previousTime = t
}

func (ew *DEA) CompletenessFraction(t float64) float64 {
	return math.Pow(ew.alpha, t-ew.previousTime*ew.sumOfWeights)
}

func (ew *DEA) Mean() float64 {
	if ew.sumOfWeights <= 0 {
		return ew.center
	}
	return ew.center + ew.sumOfData/ew.sumOfWeights
}

func (ew *DEA) Var() float64 {

	w := ew.sumOfWeights
	if w <= 0 {
		return 0
	}

	m := ew.sumOfData / w

	// Weighted population variance in centered coordinates.  Centering keeps
	// the two large terms (second moment and mean squared) of comparable,
	// small magnitude instead of cancelling epoch-scale squares.
	raw := ew.sumOfSquaredData/w - m*m

	// For independent samples with variance sigma^2 the weighted variance
	// has expectation sigma^2 * (1 - Q/W^2), where Q = sum w_i^2.  Dividing
	// by that factor removes the bias for the actual (possibly irregular)
	// weight profile at every update.
	profile := ew.sumOfWeightSquares / (w * w)
	denom := 1 - profile
	if denom <= 0 {
		// Only one effective observation (e.g. the first sample).
		return 0
	}

	v := raw / denom
	if !(v >= 0) || math.IsInf(v, 0) {
		// Never report a negative or non-finite variance.
		return 0
	}
	return v
}

func (ew *DEA) Stddev() float64 {
	return math.Sqrt(ew.Var())
}

func minf(a, b float64) float64 {
	if a < b {
		return a
	}
	return b
}
