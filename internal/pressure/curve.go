// Package pressure holds the pure pen-pressure domain logic: response-curve
// validation/interpolation and the press/release contact state machine.
// It has no dependency on the browser, the HTTP layer or any vendor SDK.
package pressure

import (
	"errors"
	"math"
)

// Point is one control point. Both axes are normalized to the range [0,1].
type Point struct {
	In  float64 `json:"in"`
	Out float64 `json:"out"`
}

// Curve is an ordered sequence of control points.
type Curve []Point

var (
	ErrCurveTooShort = errors.New("curve must contain at least two control points")
	ErrCurveEndpoint = errors.New("curve endpoints must be fixed at (0,0) and (1,1)")
	ErrCurveRange    = errors.New("curve inputs and outputs must stay within [0,1]")
	ErrCurveInput    = errors.New("curve inputs must be strictly increasing")
	ErrCurveOutput   = errors.New("curve outputs must be non-decreasing")
)

// ValidateCurve enforces every rule of a publishable curve:
// endpoints fixed at (0,0)/(1,1), all values in [0,1], strictly increasing
// inputs and non-decreasing outputs. An invalid draft must never reach the
// store, so there is no "save half a curve" code path.
func ValidateCurve(c Curve) error {
	if len(c) < 2 {
		return ErrCurveTooShort
	}
	for i, p := range c {
		if math.IsNaN(p.In) || math.IsNaN(p.Out) ||
			p.In < 0 || p.In > 1 || p.Out < 0 || p.Out > 1 {
			return ErrCurveRange
		}
		if i == 0 && (p.In != 0 || p.Out != 0) {
			return ErrCurveEndpoint
		}
		if i == len(c)-1 && (p.In != 1 || p.Out != 1) {
			return ErrCurveEndpoint
		}
		if i > 0 {
			prev := c[i-1]
			if !(p.In > prev.In) {
				return ErrCurveInput
			}
			if p.Out < prev.Out {
				return ErrCurveOutput
			}
		}
	}
	return nil
}

// Map maps a raw pressure value through the curve with piecewise linear
// interpolation between neighboring control points. Values outside [0,1]
// clamp to the fixed endpoints.
func (c Curve) Map(raw float64) (float64, error) {
	if err := ValidateCurve(c); err != nil {
		return 0, err
	}
	if raw <= 0 {
		return c[0].Out, nil
	}
	if raw >= 1 {
		return c[len(c)-1].Out, nil
	}
	for i := 1; i < len(c); i++ {
		if raw <= c[i].In {
			a, b := c[i-1], c[i]
			t := (raw - a.In) / (b.In - a.In)
			return a.Out + t*(b.Out-a.Out), nil
		}
	}
	return c[len(c)-1].Out, nil
}

// IdentityCurve is the built-in default response curve.
func IdentityCurve() Curve {
	return Curve{{In: 0, Out: 0}, {In: 1, Out: 1}}
}
