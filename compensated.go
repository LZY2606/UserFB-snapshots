package stats

import "math"

// exponentOf returns e such that max*2^-e has magnitude in [0.5, 1), or 0
// when max is 0, Inf or NaN.
func exponentOf(max float64) int {
	_, e := math.Frexp(max)
	return e
}

// scaleExponent returns s such that multiplying a float64 of magnitude
// 2^e by 2^s is exact and leaves the result in a normal range. s is clamped
// so that 2^s is itself a normal number, which makes the multiplication
// exact for every finite input, including subnormals.
func scaleExponent(e int) int {
	s := -e
	if s > 1022 {
		s = 1022
	} else if s < -1022 {
		s = -1022
	}
	return s
}

// pow2 returns 2^e for a normal exponent e.
func pow2(e int) float64 {
	return math.Ldexp(1, e)
}

// The regression and harmonic mean sums use compensated (Kahan) summation,
// which keeps the rounding error of every addition so that a sum of many
// terms is accurate to about one ulp:
//
//	y := term - comp
//	t := sum + y
//	comp = (t - sum) - y
//	sum = t
//
// These five operations are inlined at each loop rather than hidden behind a
// pointer-receiver method: the compiler cannot keep a pointer-receiver
// accumulator in registers, which makes it an order of magnitude slower.
//
// addCompensated and addProduct are used where the loop is cheap compared to
// a function call (the ones dominated by math.Log or math.Exp).

// addCompensated adds x to a compensated (Kahan) sum and returns the new
// running sum and rounding error.
func addCompensated(sum, comp, x float64) (float64, float64) {
	y := x - comp
	t := sum + y
	comp = (t - sum) - y
	return t, comp
}

// addProduct is addCompensated for the product a*b, including the exact
// rounding error of the product, which a fused multiply-add provides.
func addProduct(sum, comp, a, b float64) (float64, float64) {
	p := a * b
	sum, comp = addCompensated(sum, comp, p)
	return addCompensated(sum, comp, math.FMA(a, b, -p))
}

// sumScaledReciprocals returns the compensated sum of m/x for every x in
// input, in four independent streams. A single compensated stream has a
// serial dependency of about ten cycles per term; with four streams the
// processor overlaps the division latency of one stream with the additions
// of another. Each stream sums every fourth term, so each is itself a
// compensated sum of a subset of the input.
func sumScaledReciprocals(input Float64Data, m float64) float64 {
	var s0, c0, s1, c1, s2, c2, s3, c3 float64
	i := 0
	n := len(input)
	for ; i+4 <= n; i += 4 {
		y := m/input[i] - c0
		t := s0 + y
		c0 = (t - s0) - y
		s0 = t
		y = m/input[i+1] - c1
		t = s1 + y
		c1 = (t - s1) - y
		s1 = t
		y = m/input[i+2] - c2
		t = s2 + y
		c2 = (t - s2) - y
		s2 = t
		y = m/input[i+3] - c3
		t = s3 + y
		c3 = (t - s3) - y
		s3 = t
	}
	for ; i < n; i++ {
		y := m/input[i] - c0
		t := s0 + y
		c0 = (t - s0) - y
		s0 = t
	}
	return ((s0 + c0) + (s1 + c1)) + ((s2 + c2) + (s3 + c3))
}
