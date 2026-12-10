package stats

import "math"

// Mean gets the average of a slice of numbers
func Mean(input Float64Data) (float64, error) {

	if input.Len() == 0 {
		return math.NaN(), EmptyInputErr
	}

	sum, _ := input.Sum()
	l := float64(input.Len())

	// The sum of finite values near math.MaxFloat64 can overflow even
	// though the mean cannot, so sum again scaled down by a power of two
	// at least the length, which is exact, and scale the mean back up.
	if math.IsInf(sum, 0) {
		_, e := math.Frexp(l)
		sum = 0
		for _, n := range input {
			sum += math.Ldexp(n, -e)
		}
		return math.Ldexp(sum/l, e), nil
	}

	return sum / l, nil
}

// GeometricMean gets the geometric mean for a slice of numbers
func GeometricMean(input Float64Data) (float64, error) {

	l := input.Len()
	if l == 0 {
		return math.NaN(), EmptyInputErr
	}

	// Get the sum of all the numbers natural logs and return an
	// error for values that cannot be included in geometric mean
	var p float64
	for _, n := range input {
		if n < 0 {
			return math.NaN(), NegativeErr
		} else if n == 0 {
			return math.NaN(), ZeroErr
		}
		p += math.Log(n)
	}

	return math.Exp(p / float64(l)), nil
}

// HarmonicMean gets the harmonic mean for a slice of numbers
//
// The result is n / (1/x1 + ... + 1/xn). Summing the reciprocals directly
// overflows for inputs below about 1/1.8e308, losing the whole result to
// underflow. The reciprocals are instead expressed relative to the largest
// input, which leaves the harmonic mean unchanged, and the terms of the sum
// are shifted by an exact power of two so that they stay in a normal range
// however many octaves separate the largest and smallest input. No term can
// overflow, and the sum only underflows where the true mean is far below the
// smallest normal number.
func HarmonicMean(input Float64Data) (float64, error) {

	l := input.Len()
	if l == 0 {
		return math.NaN(), EmptyInputErr
	}

	// Get the largest and smallest finite input and return an error for
	// values that cannot be included in harmonic mean.
	var max, min float64
	for _, n := range input {
		if n < 0 {
			return math.NaN(), NegativeErr
		} else if n == 0 {
			return math.NaN(), ZeroErr
		} else if math.IsInf(n, 1) {
			continue
		}
		if n > max {
			max = n
		}
		if min == 0 || n < min {
			min = n
		}
	}
	if max == 0 {
		// Every input is infinite, so every reciprocal is zero.
		return math.Inf(1), nil
	}

	// The sum of min/x has terms between min/max and 1, so it is shifted by
	// 2^c to keep every term in [2^-1074, 2). min/x is formed first, so the
	// shift cannot overflow; a term that underflows to zero is smaller than
	// every other term by more than 2^1074 and cannot affect the result.
	mn, en := math.Frexp(min)
	_, em := math.Frexp(max)
	c := 800 - (em - en)
	if c < -1022 {
		c = -1022
	}
	shift := math.Ldexp(1, c)

	// The sum is accumulated in four independent compensated streams: one
	// stream has a serial dependency of several cycles per term, while four
	// streams let the processor overlap their additions.
	var s0, c0, s1, c1, s2, c2, s3, c3 float64
	i := 0
	n := len(input)
	for ; i+4 <= n; i += 4 {
		t := (min/input[i])*shift - c0
		u := s0 + t
		c0 = (u - s0) - t
		s0 = u
		t = (min/input[i+1])*shift - c1
		u = s1 + t
		c1 = (u - s1) - t
		s1 = u
		t = (min/input[i+2])*shift - c2
		u = s2 + t
		c2 = (u - s2) - t
		s2 = u
		t = (min/input[i+3])*shift - c3
		u = s3 + t
		c3 = (u - s3) - t
		s3 = u
	}
	for ; i < n; i++ {
		t := (min/input[i])*shift - c0
		u := s0 + t
		c0 = (u - s0) - t
		s0 = u
	}
	sum := ((s0 + c0) + (s1 + c1)) + ((s2 + c2) + (s3 + c3))

	// The result is n*min*2^c/sum. Split sum into a mantissa and exponent
	// so that n/sum cannot overflow before the final exact scaling, which is
	// then rounded once, including to a subnormal result.
	sumM, sumE := math.Frexp(sum)
	return math.Ldexp((float64(l)/sumM)*mn, en-sumE+c), nil
}
