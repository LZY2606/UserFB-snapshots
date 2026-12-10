package stats

import "math"

// Series is a container for a series of data
type Series []Coordinate

// Coordinate holds the data in a series
type Coordinate struct {
	X, Y float64
}

// LinearRegression finds the least squares linear regression on data series.
// A series without at least two distinct X values returns ErrBounds.
//
// The fit is computed in coordinates scaled to unit range and referred to the
// first point, so that adding a constant to X or Y, multiplying either axis by
// a power of two, or changing the order of the points does not change the
// result. The sums use compensated summation, which keeps the slope accurate
// to a few ulp of the exact rational least squares solution even when the
// offsets cancel most of the digits.
func LinearRegression(s Series) (regressions Series, err error) {

	if len(s) == 0 {
		return nil, EmptyInputErr
	}

	// Scale both axes by a power of two so that the largest magnitude is in
	// [0.5, 1). The scaling is exact.
	var maxX, maxY float64
	for _, coordinate := range s {
		if a := math.Abs(coordinate.X); a > maxX {
			maxX = a
		}
		if a := math.Abs(coordinate.Y); a > maxY {
			maxY = a
		}
	}
	scaleX := pow2(scaleExponent(exponentOf(maxX)))
	scaleY := pow2(scaleExponent(exponentOf(maxY)))

	// Refer the scaled coordinates to the first point. The differences are
	// small and exactly representable when the points are close together,
	// which removes the cancellation a large offset would otherwise cause.
	x0 := s[0].X * scaleX
	y0 := s[0].Y * scaleY

	// Compensated sums of dx and dy.
	var sumDX, compDX, sumDY, compDY float64
	for _, coordinate := range s {
		sumDX, compDX = addCompensated(sumDX, compDX, coordinate.X*scaleX-x0)
		sumDY, compDY = addCompensated(sumDY, compDY, coordinate.Y*scaleY-y0)
	}
	n := float64(len(s))
	meanDX := sumDX / n
	meanDY := sumDY / n

	// Compensated sums of dx*dx and dx*dy, including the exact rounding
	// error of each product (available from a fused multiply-add).
	var sumXX, compXX, sumXY, compXY float64
	for _, coordinate := range s {
		dx := coordinate.X*scaleX - x0 - meanDX
		dy := coordinate.Y*scaleY - y0 - meanDY
		p := dx * dx
		sumXX, compXX = addCompensated(sumXX, compXX, p)
		sumXX, compXX = addCompensated(sumXX, compXX, math.FMA(dx, dx, -p))
		p = dx * dy
		sumXY, compXY = addCompensated(sumXY, compXY, p)
		sumXY, compXY = addCompensated(sumXY, compXY, math.FMA(dx, dy, -p))
	}
	variance := sumXX + compXX
	if variance == 0 {
		return nil, ErrBounds
	}
	gradient := (sumXY + compXY) / variance

	regressions = make(Series, len(s))
	for j, coordinate := range s {
		dx := coordinate.X*scaleX - x0 - meanDX
		regressions[j] = Coordinate{
			X: coordinate.X,
			Y: (y0 + meanDY + gradient*dx) / scaleY,
		}
	}

	return regressions, nil
}

// ExponentialRegression returns an exponential regression on data series.
// A non-positive Y value returns ErrYCoord, and a series without at least two
// distinct X values returns ErrBounds.
//
// Y values are multiplied by a power of two before fitting, and the result is
// scaled back by that power, so multiplying the data by any power of two
// multiplies the prediction by the same power.
func ExponentialRegression(s Series) (regressions Series, err error) {

	if len(s) == 0 {
		return nil, EmptyInputErr
	}

	var maxX, maxY float64
	for _, coordinate := range s {
		if coordinate.Y <= 0 {
			return nil, ErrYCoord
		}
		if a := math.Abs(coordinate.X); a > maxX {
			maxX = a
		}
		if a := math.Abs(coordinate.Y); a > maxY {
			maxY = a
		}
	}
	scaleX := pow2(scaleExponent(exponentOf(maxX)))
	scaleY := pow2(scaleExponent(exponentOf(maxY)))

	// Work with Y scaled by 2^-eY: log(Y) = log(Y*2^-eY) + eY*log(2), and the
	// constant is absorbed by the fitted intercept.
	x0 := s[0].X * scaleX

	var sumY, compY, sumXY, compXY, sumYLogY, compYLogY float64
	for _, coordinate := range s {
		ys := coordinate.Y * scaleY
		dxs := coordinate.X*scaleX - x0
		logY := math.Log(ys)
		sumY, compY = addCompensated(sumY, compY, ys)
		p := dxs * ys
		sumXY, compXY = addCompensated(sumXY, compXY, p)
		sumXY, compXY = addCompensated(sumXY, compXY, math.FMA(dxs, ys, -p))
		p = ys * logY
		sumYLogY, compYLogY = addCompensated(sumYLogY, compYLogY, p)
		sumYLogY, compYLogY = addCompensated(sumYLogY, compYLogY, math.FMA(ys, logY, -p))
	}
	sumY += compY
	meanDeltaX := (sumXY + compXY) / sumY
	meanLogY := (sumYLogY + compYLogY) / sumY

	// The weights and residuals in the second pass are used through their
	// products, so they are formed first and the product is accumulated with
	// its own rounding error.
	var covariance, compCov, varianceSum, compVar float64
	for _, coordinate := range s {
		ys := coordinate.Y * scaleY
		dx := coordinate.X*scaleX - x0 - meanDeltaX
		w := ys * dx
		logY := math.Log(ys)
		p := w * (logY - meanLogY)
		covariance, compCov = addCompensated(covariance, compCov, p)
		covariance, compCov = addCompensated(covariance, compCov, math.FMA(w, logY-meanLogY, -p))
		p = w * dx
		varianceSum, compVar = addCompensated(varianceSum, compVar, p)
		varianceSum, compVar = addCompensated(varianceSum, compVar, math.FMA(w, dx, -p))
	}
	variance := varianceSum + compVar
	if variance == 0 {
		return nil, ErrBounds
	}
	b := (covariance + compCov) / variance

	regressions = make(Series, len(s))
	for j, coordinate := range s {
		dx := coordinate.X*scaleX - x0 - meanDeltaX
		regressions[j] = Coordinate{
			X: coordinate.X,
			Y: math.Exp(meanLogY+b*dx) / scaleY,
		}
	}

	return regressions, nil
}

// LogarithmicRegression returns a logarithmic regression on data series.
// A non-positive X value or a series without at least two distinct X values
// returns ErrBounds.
//
// The fit uses math.Log(X) values referred to the first point, so a power of
// two scaling of X, which adds a constant to every logarithm, leaves the
// result unchanged, and large logarithms do not cancel in the sums.
func LogarithmicRegression(s Series) (regressions Series, err error) {

	if len(s) == 0 {
		return nil, EmptyInputErr
	}
	if s[0].X <= 0 {
		return nil, ErrBounds
	}

	var maxY float64
	for _, coordinate := range s {
		if coordinate.X <= 0 {
			return nil, ErrBounds
		}
		if a := math.Abs(coordinate.Y); a > maxY {
			maxY = a
		}
	}
	scaleY := pow2(scaleExponent(exponentOf(maxY)))
	y0 := s[0].Y * scaleY
	logX0 := math.Log(s[0].X)

	var sumDX, compDX, sumDY, compDY float64
	for _, coordinate := range s {
		sumDX, compDX = addCompensated(sumDX, compDX, math.Log(coordinate.X)-logX0)
		sumDY, compDY = addCompensated(sumDY, compDY, coordinate.Y*scaleY-y0)
	}
	n := float64(len(s))
	meanDX := sumDX / n
	meanDY := sumDY / n

	var covariance, compCov, varianceSum, compVar float64
	for _, coordinate := range s {
		dx := math.Log(coordinate.X) - logX0 - meanDX
		dy := coordinate.Y*scaleY - y0 - meanDY
		p := dx * dy
		covariance, compCov = addCompensated(covariance, compCov, p)
		covariance, compCov = addCompensated(covariance, compCov, math.FMA(dx, dy, -p))
		p = dx * dx
		varianceSum, compVar = addCompensated(varianceSum, compVar, p)
		varianceSum, compVar = addCompensated(varianceSum, compVar, math.FMA(dx, dx, -p))
	}
	variance := varianceSum + compVar
	if variance == 0 {
		return nil, ErrBounds
	}
	a := (covariance + compCov) / variance

	regressions = make(Series, len(s))
	for j, coordinate := range s {
		dx := math.Log(coordinate.X) - logX0 - meanDX
		regressions[j] = Coordinate{
			X: coordinate.X,
			Y: (y0 + meanDY + a*dx) / scaleY,
		}
	}

	return regressions, nil
}
