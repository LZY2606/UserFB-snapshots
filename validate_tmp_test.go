package stats_test

import (
	"fmt"
	"math"
	"math/big"
	"math/rand"
	"testing"

	"github.com/montanaflynn/stats"
)

// exactHarmonic computes n / sum(1/x) with exact rational arithmetic, rounded
// to float64.
func exactHarmonic(xs []float64) float64 {
	inv := new(big.Rat)
	one := big.NewRat(1, 1)
	for _, x := range xs {
		inv.Add(inv, new(big.Rat).Quo(one, new(big.Rat).SetFloat64(x)))
	}
	r := new(big.Rat).Quo(big.NewRat(int64(len(xs)), 1), inv)
	f, _ := r.Float64()
	return f
}

func TestHarmonicMeanExtremes(t *testing.T) {
	rng := rand.New(rand.NewSource(3))
	bases := [][]float64{
		{1, 2, 3, 4, 5},
		{1e-310, 2e-310, 4e-310, 8e-310},
		{5e-324, 1e-320, 2e-323},
		{math.MaxFloat64, math.MaxFloat64 / 2, 1e300},
		{math.MaxFloat64, 5e-324},
		{1e-300, 1.7e308},
		{1e-320, 1e-320, 1e-320},
		{1, 1e-300},
	}
	for _, base := range bases {
		want := exactHarmonic(base)
		got, err := stats.HarmonicMean(base)
		if err != nil {
			t.Errorf("%v: %v", base, err)
			continue
		}
		if u := ulpDiff(got, want); u > 4 {
			t.Errorf("%v: harmonic mean %v, want %v (%.1f ulp)", base, got, want, u)
		}
	}
	// Random data across many scales, each scaled by powers of two.
	for trial := 0; trial < 50; trial++ {
		n := 1 + rng.Intn(20)
		base := make([]float64, n)
		for i := range base {
			base[i] = math.Ldexp(0.5+rng.Float64(), rng.Intn(60)-30)
		}
		for _, e := range []int{-1000, -900, -100, 0, 100, 900, 1000} {
			xs := make([]float64, n)
			ok := true
			for i := range base {
				xs[i] = math.Ldexp(base[i], e)
				if math.IsInf(xs[i], 0) || xs[i] == 0 {
					ok = false
				}
			}
			if !ok {
				continue
			}
			got, err := stats.HarmonicMean(xs)
			if err != nil {
				t.Errorf("scale %d: %v", e, err)
				continue
			}
			// Rounding to a subnormal output is coarse, so compare in ulp
			// of the actual reference value.
			wantScaled := exactHarmonic(xs)
			if wantScaled == 0 {
				if got != 0 {
					t.Errorf("scale %d: harmonic mean %v, want 0", e, got)
				}
				continue
			}
			if u := ulpDiff(got, wantScaled); u > 4 {
				t.Errorf("scale %d: harmonic mean %v, want %v (%.1f ulp), data %v", e, got, wantScaled, u, base)
			}
		}
	}
}

func TestExponentialRegressionScaling(t *testing.T) {
	rng := rand.New(rand.NewSource(5))
	n := 64
	xs := make([]float64, n)
	ys := make([]float64, n)
	for i := range xs {
		xs[i] = float64(i) + 0.3*rng.Float64()
		ys[i] = math.Exp(0.1*float64(i)) * (1 + 0.02*rng.NormFloat64())
	}
	mk := func(e int) stats.Series {
		s := make(stats.Series, n)
		for i := range s {
			s[i] = stats.Coordinate{X: xs[i], Y: math.Ldexp(ys[i], e)}
		}
		return s
	}
	base, err := stats.ExponentialRegression(mk(0))
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range []int{-1000, -500, 0, 500, 1000} {
		s := mk(e)
		// The correct prediction scales exactly by 2^e.
		_ = e
		for i := range s {
			if math.IsInf(s[i].Y, 0) || s[i].Y == 0 {
				t.Fatalf("scale %d does not fit float64", e)
			}
		}
		got, err := stats.ExponentialRegression(s)
		if err != nil {
			t.Errorf("scale %d: %v", e, err)
			continue
		}
		for i := range got {
			want := math.Ldexp(base[i].Y, e)
			if rel := math.Abs(got[i].Y-want) / math.Abs(want); rel > 1e-10 {
				t.Errorf("scale %d point %d: %v vs %v rel %.3g", e, i, got[i].Y, want, rel)
			}
		}
	}
	// Subnormal scale for those points that remain representable.
	s := mk(-1070)
	got, err := stats.ExponentialRegression(s)
	if err != nil {
		t.Errorf("subnormal scale: %v", err)
	} else {
		for i := range got {
			// Below a subnormal output's own granularity, compare in ulp.
			want := math.Ldexp(base[i].Y, -1070)
			if want == 0 || math.Abs(want) < math.SmallestNonzeroFloat64*4 {
				continue
			}
			if u := ulpDiff(got[i].Y, want); u > 4 && math.Abs(got[i].Y-want)/math.Abs(want) > 1e-10 {
				t.Errorf("subnormal point %d: %v vs %v (%.1f ulp)", i, got[i].Y, want, u)
			}
		}
	}
}


// expBigNeg computes exp(z) in arbitrary-precision arithmetic. Writing
// z = k ln2 + r leaves |r| <= ln2/2, so the Taylor series converges at once.
func expBigNeg(z *big.Float, prec uint) *big.Float {
	_ = fmt.Sprint
	kf := new(big.Float).SetPrec(prec).Quo(z, bigLn2(prec))
	ki, _ := kf.Int64()
	// Exact k*ln2 at twice the working precision.
	kmul := new(big.Float).SetPrec(2 * prec).Mul(
		new(big.Float).SetPrec(2 * prec).SetInt64(ki), bigLn2(2*prec))
	r := new(big.Float).SetPrec(2 * prec).Sub(z, kmul)

	term := new(big.Float).SetPrec(2 * prec).SetInt64(1)
	sum := new(big.Float).SetPrec(2 * prec).SetInt64(1)
	for i := int64(1); i < 400; i++ {
		term.Mul(term, r)
		term.Quo(term, new(big.Float).SetPrec(2*prec).SetInt64(i))
		sum.Add(sum, term)
		if term.Sign() == 0 {
			break
		}
	}
	sum.SetPrec(prec)
	return sum.SetMantExp(sum, int(ki))
}

func bigLn2(prec uint) *big.Float {
	f := new(big.Float).SetPrec(prec)
	f.SetString("00.693147180559945309417232121458176568075500134360255254120680009493393621969694715605863326996418687542001481020570685733685520235758130557032670751635075961930727570828371435190307038623891673471123350115364497955239120475172681574932065155524734139525882950453007095326366642654104239157814952043740430385500801944170641671518644712839968171784546957026271631064546150257207402481637773389638550695260668341137273873722928956493547025762652098859693201965058554764703306793654432547632744951250406069438147104689946506220167720424524529612687946546193165174681392672504103802546259656869144192871608293803172714367782654877566485085674077648451464439940461422603193096735402574446070308096085002881334137916993463402482732736709699321300491793681444940970605652341928256892218314208113306761349492090204838732443020158661502237374317234352563397643982662502245748256610010572741106451480630339123546620600353401728919170689819919526190425077679842473024")
	return f
}

// bigSigmoid returns the correctly rounded float64 of 1/(1+exp(-x)).
func bigSigmoid(x float64) float64 {
	if x <= -746 {
		return 0 // exp(x) is below half the smallest subnormal
	}
	prec := uint(300)
	xf := new(big.Float).SetPrec(prec).SetFloat64(x)
	one := new(big.Float).SetPrec(prec).SetInt64(1)
	den := new(big.Float).SetPrec(prec).Add(one, expBigNeg(new(big.Float).SetPrec(prec).Neg(xf), prec))
	q := new(big.Float).SetPrec(prec).Quo(one, den)
	f, _ := q.Float64()
	return f
}

func TestSigmoidAccuracy(t *testing.T) {
	rng := rand.New(rand.NewSource(11))
	check := func(x float64) {
		got, err := stats.Sigmoid([]float64{x})
		if err != nil {
			t.Errorf("Sigmoid(%v): %v", x, err)
			return
		}
		want := bigSigmoid(x)
		if got[0] == 0 && want != 0 {
			t.Errorf("Sigmoid(%v) = 0, want %v", x, want)
			return
		}
		if u := ulpDiff(got[0], want); u > 4 {
			t.Errorf("Sigmoid(%v) = %v, want %v (%.1f ulp)", x, got[0], want, u)
		}
	}
	for _, x := range []float64{
		0, 1, -1, 0.5, -0.5, 17, -17, 20, -20, 21, -21, 709, -709, 710, -710,
		730, -730, 740, -740, 744, -744, 745, -745, 746, -746, 750, -750,
		math.MaxFloat64, -math.MaxFloat64, math.SmallestNonzeroFloat64,
		-math.SmallestNonzeroFloat64, 1e-300, -1e-300, 1e-10, -1e-10,
	} {
		check(x)
	}
	for i := 0; i < 400; i++ {
		check(1600*rng.Float64() - 800)
	}
	for i := 0; i < 100; i++ {
		check(math.Ldexp(rng.Float64(), rng.Intn(200)-100))
		check(-math.Ldexp(rng.Float64(), rng.Intn(200)-100))
	}
}

func TestAllocations(t *testing.T) {
	n := 4096
	rng := rand.New(rand.NewSource(13))
	s := make(stats.Series, n)
	d := make(stats.Float64Data, n)
	for i := range s {
		s[i] = stats.Coordinate{X: float64(i + 1), Y: 1 + rng.Float64()}
		d[i] = 0.1 + rng.Float64()
	}
	cases := []struct {
		name string
		f    func()
		max  float64
	}{
		{"LinearRegression", func() { stats.LinearRegression(s) }, 1.5},
		{"ExponentialRegression", func() { stats.ExponentialRegression(s) }, 1.5},
		{"LogarithmicRegression", func() { stats.LogarithmicRegression(s) }, 1.5},
		{"HarmonicMean", func() { stats.HarmonicMean(d) }, 0},
		{"Sigmoid", func() { stats.Sigmoid(d) }, 1},
	}
	for _, c := range cases {
		got := testing.AllocsPerRun(20, c.f)
		if got > c.max {
			t.Errorf("%s: %.1f allocations, want at most %.1f", c.name, got, c.max)
		}
	}
}

var _ = fmt.Sprint
