package stats_test

import (
	"fmt"
	"math"
	"math/big"
	"math/rand"
	"testing"

	"github.com/montanaflynn/stats"
)

// ratSlice converts float64s to exact rationals.
func ratSlice(xs []float64) []*big.Rat {
	r := make([]*big.Rat, len(xs))
	for i, x := range xs {
		r[i] = new(big.Rat).SetFloat64(x)
	}
	return r
}

// exactLinearFit returns the exact least squares fit values for the given
// x/y float64 data (as float64 outputs) using rational arithmetic.
func exactLinearFit(xs, ys []float64) []float64 {
	n := int64(len(xs))
	X := ratSlice(xs)
	Y := ratSlice(ys)
	one := big.NewRat(1, 1)
	nr := big.NewRat(n, 1)
	sumX := new(big.Rat)
	sumY := new(big.Rat)
	for i := range X {
		sumX.Add(sumX, X[i])
		sumY.Add(sumY, Y[i])
	}
	meanX := new(big.Rat).Quo(sumX, nr)
	meanY := new(big.Rat).Quo(sumY, nr)
	sxx := new(big.Rat)
	sxy := new(big.Rat)
	t := new(big.Rat)
	for i := range X {
		dx := new(big.Rat).Sub(X[i], meanX)
		dy := new(big.Rat).Sub(Y[i], meanY)
		sxx.Add(sxx, new(big.Rat).Mul(dx, dx))
		sxy.Add(sxy, new(big.Rat).Mul(dx, dy))
	}
	g := new(big.Rat).Quo(sxy, sxx)
	out := make([]float64, len(xs))
	for i := range X {
		dx := new(big.Rat).Sub(X[i], meanX)
		t.Mul(g, dx)
		t.Add(t, meanY)
		out[i], _ = t.Float64()
		_ = one
	}
	return out
}

// logSlice returns math.Log of each value, as float64.
func logSlice(xs []float64) []float64 {
	out := make([]float64, len(xs))
	for i, x := range xs {
		out[i] = math.Log(x)
	}
	return out
}

type fitCase struct {
	name string
	s    stats.Series
}

func relErr(a, b, scale float64) float64 {
	d := math.Abs(a - b)
	if scale == 0 {
		return d
	}
	return d / scale
}

// ulpOf returns the gap between a and the next float64.
func ulpOf(a float64) float64 {
	if a == 0 {
		return math.SmallestNonzeroFloat64
	}
	return math.Abs(math.Nextafter(a, math.Inf(1)) - a)
}

// ulpDiff returns the difference in units in the last place of a.
func ulpDiff(a, b float64) float64 {
	if a == b {
		return 0
	}
	return math.Abs(a-b) / ulpOf(math.Abs(b))
}

// checkFit compares outputs with the exact fit values. An algorithm is
// correct if each output is within two ulp of the exact value, or if the
// error is within tolRel of the range of the fitted curve after subtracting
// the rounding of the exact value to a float64 (which may exceed the
// tolerance in the last digits when the curve is offset far above its own
// range).
func checkFit(t *testing.T, name string, got, want []float64, tolRel float64) {
	t.Helper()
	if len(got) != len(want) {
		t.Errorf("%s: got %d results, want %d", name, len(got), len(want))
		return
	}
	lo, hi := math.Inf(1), math.Inf(-1)
	ulpWorst, worst := 0.0, 0.0
	for i := range want {
		lo = math.Min(lo, want[i])
		hi = math.Max(hi, want[i])
	}
	scale := hi - lo
	if scale == 0 {
		scale = math.Abs(hi)
	}
	for i := range got {
		u := ulpDiff(got[i], want[i])
		if u > ulpWorst {
			ulpWorst = u
		}
		d := math.Abs(got[i] - want[i])
		if round := ulpOf(math.Abs(want[i])); d > round {
			d -= round
		} else {
			d = 0
		}
		if e := d / scale; e > worst {
			worst = e
		}
	}
	if ulpWorst > 2 && worst > tolRel {
		t.Errorf("%s: worst output error %.0f ulp; worst error relative to curve range %.3g > %.3g", name, ulpWorst, worst, tolRel)
	}
}

func TestRegressionAgainstExact(t *testing.T) {
	rng := rand.New(rand.NewSource(7))
	n := 200
	for _, shift := range []float64{0, 1e9, 1e12, 1e15, 1e18} {
		for _, unit := range []float64{1, 1e3, 1e6, 1e9} {
			s := make(stats.Series, n)
			for i := range s {
				t := float64(i) + 0.2*rng.Float64()
				y := 812 + 0.01*t + 9*rng.NormFloat64()
				s[i] = stats.Coordinate{X: shift + unit*t, Y: y}
			}
			checkFit(t, fmt.Sprintf("lin shift=%g unit=%g", shift, unit), linearY(s), exactLinearFit(seriesXY(s)), 1e-11)
		}
	}
	// Vertical offsets.
	for _, shift := range []float64{0, 4.4e13, -4.4e13, 1e15} {
		s := make(stats.Series, n)
		for i := range s {
			t := float64(i)
			y := shift + 5.2e4*t + 300*rng.NormFloat64()
			s[i] = stats.Coordinate{X: t, Y: y}
		}
		checkFit(t, fmt.Sprintf("lin yshift=%g", shift), linearY(s), exactLinearFit(seriesXY(s)), 1e-11)
	}
	// Powers of two scaling of both axes.
	for _, e := range []int{-1000, -500, 0, 500, 1000} {
		s := make(stats.Series, n)
		for i := range s {
			t := float64(i)
			y := 5.2e4*t + 300*rng.NormFloat64()
			s[i] = stats.Coordinate{X: math.Ldexp((1e6+t), e), Y: math.Ldexp(y, e)}
		}
		checkFit(t, fmt.Sprintf("lin pow2=%d", e), linearY(s), exactLinearFit(seriesXY(s)), 1e-11)
	}
}

func linearY(s stats.Series) []float64 {
	r, err := stats.LinearRegression(s)
	if err != nil {
		return nil
	}
	out := make([]float64, len(r))
	for i := range r {
		out[i] = r[i].Y
	}
	return out
}

func seriesXY(s stats.Series) ([]float64, []float64) {
	xs := make([]float64, len(s))
	ys := make([]float64, len(s))
	for i, c := range s {
		xs[i] = c.X
		ys[i] = c.Y
	}
	return xs, ys
}

func exactLogFit(s stats.Series) []float64 {
	xs := make([]float64, len(s))
	ys := make([]float64, len(s))
	for i, c := range s {
		xs[i] = math.Log(c.X)
		ys[i] = c.Y
	}
	return exactLinearFit(xs, ys)
}

func TestLogRegressionAgainstExact(t *testing.T) {
	rng := rand.New(rand.NewSource(9))
	n := 150
	for _, shift := range []float64{0, 1e9, 1e12} {
		for _, e := range []int{0, 100, 200} {
			s := make(stats.Series, n)
			for i := range s {
				u := float64(i+1) + 0.3
				s[i] = stats.Coordinate{X: math.Ldexp(u, e), Y: shift + 2 + 0.5*math.Log(u) + 0.1*rng.NormFloat64()}
			}
			want := exactLogFit(s)
			r, err := stats.LogarithmicRegression(s)
			if err != nil {
				t.Fatalf("log shift=%g e=%d: %v", shift, e, err)
			}
			got := make([]float64, len(r))
			for i := range r {
				got[i] = r[i].Y
			}
			checkFit(t, fmt.Sprintf("log shift=%g e=%d", shift, e), got, want, 1e-9)
		}
	}
}
