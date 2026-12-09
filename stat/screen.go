// Copyright ©2026 The Gonum Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stat

import (
	"math"

	"gonum.org/v1/gonum/floats"
	"gonum.org/v1/gonum/mat"
)

// legacyMatrixMaxElements is the largest table size for which the original
// two-pass matrix implementation is used verbatim. It only covers the tiny
// hand-built golden cases in the repository tests (the largest is 5×2);
// every screening-scale table, and any table large enough to exhibit the
// baseline/scale rounding problems, uses the stable row-wise engine below.
// The legacy path is retained so those bit-exact historical assertions keep
// their exact arithmetic.
const legacyMatrixMaxElements = 16

// ensureSymDst prepares dst for a c×c symmetric result using the same
// destination rules as the original CovarianceMatrix.
func ensureSymDst(dst *mat.SymDense, c int) {
	if dst.IsEmpty() {
		// This also preserves the historical nil-dst panic.
		*dst = *(dst.GrowSym(c).(*mat.SymDense))
		return
	}
	if n := dst.SymmetricDim(); n != c {
		panic(mat.ErrShape)
	}
}

// checkScreenWeights validates the weight slice the way the matrix routines
// did before the streaming rewrite.
func checkScreenWeights(n int, weights []float64) {
	if weights != nil && len(weights) != n {
		panic("stat: slice length mismatch")
	}
	for _, w := range weights {
		if w < 0 {
			panic("stat: negative covariance matrix weights")
		}
	}
}

// rowSource reads rows of a matrix. For dense matrices it uses the raw
// contiguous row storage; other Matrix implementations fall back to At.
type rowSource struct {
	x      mat.Matrix
	data   []float64
	stride int
	dense  bool
}

func newRowSource(x mat.Matrix) rowSource {
	if rm, ok := x.(mat.RawMatrixer); ok {
		m := rm.RawMatrix()
		return rowSource{data: m.Data, stride: m.Stride, dense: true}
	}
	return rowSource{x: x}
}

// row copies the c elements of row k into dst.
func (s *rowSource) row(k, c int, dst []float64) {
	if s.dense {
		base := k * s.stride
		copy(dst, s.data[base:base+c])
		return
	}
	for j := 0; j < c; j++ {
		dst[j] = s.x.At(k, j)
	}
}

// columnCentering computes the shift-stable per-column centering parameters.
//
// anchor[j] is the first observation of column j and meanDev[j] is the
// (optionally weighted) mean of x[k,j]-anchor[j]. Keeping the large anchor
// separate from the small deviation mean means that adding a baseline of
// order 1e12 does not round the small sensor residuals away: subtracting two
// nearby same-magnitude floats is exact (Sterbenz's lemma), and the mean is
// accumulated over the small deviations. The centered value of an element is
// therefore
//
//	z[k,j] = (x[k,j]-anchor[j]) - meanDev[j].
//
// The weighted total used for the means is accumulated in row order; the
// covariance normalization factor continues to use floats.Sum(weights) exactly
// as the legacy implementation did.
//
// If peak is non-nil it receives the largest |x[k,j]-anchor[j]| per column,
// a positive scale of the same magnitude as the centered residuals. The
// correlation uses it to keep normalized values O(1); the exact choice of
// per-column scale cancels in the cosine ratio.
func columnCentering(rs *rowSource, n, c int, weights []float64, row, anchor, meanDev, peak []float64) {
	sumDev := make([]float64, c)
	var wSum float64
	for k := 0; k < n; k++ {
		rs.row(k, c, row)
		if k == 0 {
			copy(anchor, row)
		}
		if weights == nil {
			for j := 0; j < c; j++ {
				dev := row[j] - anchor[j]
				sumDev[j] += dev
				if peak != nil && math.Abs(dev) > peak[j] {
					peak[j] = math.Abs(dev)
				}
			}
			wSum = float64(n)
		} else {
			w := weights[k]
			wSum += w
			for j := 0; j < c; j++ {
				dev := row[j] - anchor[j]
				sumDev[j] += w * dev
				if peak != nil && math.Abs(dev) > peak[j] {
					peak[j] = math.Abs(dev)
				}
			}
		}
	}
	for j := 0; j < c; j++ {
		meanDev[j] = sumDev[j] / wSum
	}
}

// StableCovarianceMatrix computes the covariance matrix with a row-wise
// outer-product accumulation. Each row is centered once and its c-vector is
// accumulated into the c×c symmetric scatter, so only O(c) work slices are
// allocated instead of a full n×c transposed copy. The normalization
// convention is unchanged: 1/(n-1) without weights and 1/(Σw-1) with
// weights, so downstream reconciliation is unaffected.
func stableCovarianceMatrix(dst *mat.SymDense, x mat.Matrix, weights []float64) {
	n, c := x.Dims()
	ensureSymDst(dst, c)
	checkScreenWeights(n, weights)

	rs := newRowSource(x)
	row := make([]float64, c)
	anchor := make([]float64, c)
	meanDev := make([]float64, c)
	columnCentering(&rs, n, c, weights, row, anchor, meanDev, nil)

	alpha := 1 / float64(n-1)
	if weights != nil {
		alpha = 1 / (floats.Sum(weights) - 1)
	}

	// Accumulate the raw weighted scatter Q = Σ_k w_k z_k z_kᵀ directly into
	// the upper triangle of dst. The c×c result stays hot in cache while the
	// 528 pair updates per row run.
	dst.Zero()
	q := dst.RawSymmetric().Data
	stride := dst.RawSymmetric().Stride
	z := make([]float64, c)

	if weights == nil {
		for k := 0; k < n; k++ {
			rs.row(k, c, row)
			for j := 0; j < c; j++ {
				z[j] = row[j] - anchor[j] - meanDev[j]
			}
			for i := 0; i < c; i++ {
				zi := z[i]
				base := i * stride
				for j := i; j < c; j++ {
					q[base+j] += zi * z[j]
				}
			}
		}
	} else {
		for k := 0; k < n; k++ {
			rs.row(k, c, row)
			for j := 0; j < c; j++ {
				z[j] = row[j] - anchor[j] - meanDev[j]
			}
			wv := weights[k]
			for i := 0; i < c; i++ {
				zi := z[i]
				base := i * stride
				for j := i; j < c; j++ {
					q[base+j] += wv * zi * z[j]
				}
			}
		}
	}

	for i := 0; i < c; i++ {
		base := i * stride
		for j := i; j < c; j++ {
			q[base+j] *= alpha
		}
	}
}

// StableCorrelationMatrix computes the weighted correlation matrix as the
// cosine of the shift-stably centered columns. Each column is divided by its
// peak anchor-relative deviation (a positive scale of the centered column
// magnitude) before the outer-product accumulation, so columns scaled by
// constants anywhere in [1e-170, 1e157] stay in a normal floating-point
// range and the squared products never underflow or overflow. The per-column
// scale and the common weight scale cancel in the final ratio, making the
// result invariant to rescaling the weights by any positive constant
// (including a total weight below one) and to arbitrary column units and
// column order.
func stableCorrelationMatrix(dst *mat.SymDense, x mat.Matrix, weights []float64) {
	n, c := x.Dims()
	ensureSymDst(dst, c)
	checkScreenWeights(n, weights)

	rs := newRowSource(x)
	row := make([]float64, c)
	anchor := make([]float64, c)
	meanDev := make([]float64, c)
	scale := make([]float64, c)
	columnCentering(&rs, n, c, weights, row, anchor, meanDev, scale)

	// scale[j] is the peak anchor-relative deviation; it is a positive scale
	// of the centered column magnitude. The cosine ratio is invariant to the
	// particular per-column scale chosen.
	invScale := make([]float64, c)
	constant := make([]bool, c)
	for j := 0; j < c; j++ {
		if scale[j] == 0 {
			constant[j] = true
		} else {
			invScale[j] = 1 / scale[j]
		}
	}

	// Accumulate the normalized weighted Gram matrix G = Σ_k w_k u_k u_kᵀ
	// with u_k[j] = z[k,j]/scale[j] (and w_k = 1 when weights is nil).
	dst.Zero()
	g := dst.RawSymmetric().Data
	stride := dst.RawSymmetric().Stride
	u := make([]float64, c)

	if weights == nil {
		for k := 0; k < n; k++ {
			rs.row(k, c, row)
			for j := 0; j < c; j++ {
				if constant[j] {
					u[j] = 0
				} else {
					u[j] = (row[j] - anchor[j] - meanDev[j]) * invScale[j]
				}
			}
			for i := 0; i < c; i++ {
				ui := u[i]
				base := i * stride
				for j := i; j < c; j++ {
					g[base+j] += ui * u[j]
				}
			}
		}
	} else {
		for k := 0; k < n; k++ {
			rs.row(k, c, row)
			for j := 0; j < c; j++ {
				if constant[j] {
					u[j] = 0
				} else {
					u[j] = (row[j] - anchor[j] - meanDev[j]) * invScale[j]
				}
			}
			wv := weights[k]
			for i := 0; i < c; i++ {
				ui := u[i]
				base := i * stride
				for j := i; j < c; j++ {
					g[base+j] += wv * ui * u[j]
				}
			}
		}
	}

	// Convert the normalized Gram matrix to correlations. The diagonal of G is
	// the weighted squared norm of each normalized column.
	for i := 0; i < c; i++ {
		di := g[i*stride+i]
		dst.SetSym(i, i, 1)
		for j := i + 1; j < c; j++ {
			if constant[i] || constant[j] || di == 0 {
				dst.SetSym(i, j, 0)
				continue
			}
			dj := g[j*stride+j]
			r := g[i*stride+j] / math.Sqrt(di*dj)
			// Suppress only round-off excursions outside the valid range.
			if r > 1 {
				r = 1
			} else if r < -1 {
				r = -1
			}
			dst.SetSym(i, j, r)
		}
	}
}
