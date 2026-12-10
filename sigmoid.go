package stats

import "math"

// Sigmoid returns the input values in the range of -1 to 1
// along the sigmoid or s-shaped curve, commonly used in
// machine learning while training neural networks as an
// activation function.
//
// The mathematically equivalent exp(x)/(1+exp(x)) form is used for very
// negative x, where 1+exp(-x) rounds to 1 and the usual formula would lose
// the whole result to underflow. When x is so negative that exp(x) is
// subnormal, the logarithm is split so that the result is still rounded
// correctly down to the smallest subnormal. Both forms are exact to a few
// ulp.
func Sigmoid(input Float64Data) ([]float64, error) {
	if input.Len() == 0 {
		return Float64Data{}, EmptyInput
	}
	s := make([]float64, len(input))
	for i, v := range input {
		s[i] = sigmoid(v)
	}
	return s, nil
}

func sigmoid(x float64) float64 {
	if x < -20 {
		if x <= -746 {
			// exp(x) is below half the smallest subnormal, so the true
			// sigmoid rounds to zero.
			return 0
		}
		if x < -700 {
			// exp(x) is subnormal and computing it directly loses most of
			// its significand. Instead reduce x modulo log(2) so that the
			// exponential is a normal number near one, and let Ldexp do the
			// single correctly rounded scaling into the subnormal range.
			// ln2 is split in two parts whose sum is accurate to 34 digits,
			// and the product k*ln2 is formed in compensated order so the
			// remainder keeps its precision.
			const ln2Hi = 0.6931471803691238
			const ln2Lo = 1.9082149292705877e-10
			k := math.Round(x * 1.4426950408889634)
			r := x - k*ln2Hi - k*ln2Lo
			y := math.Ldexp(math.Exp(r), int(k))
			return y / (1 + y)
		}
		e := math.Exp(x)
		return e / (1 + e)
	}
	return 1 / (1 + math.Exp(-x))
}
