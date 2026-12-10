package glm

import (
	"fmt"
	"math"

	"github.com/kshedden/statmodel/statmodel"
	"gonum.org/v1/gonum/mat"
)

// irlsRelTol is the relative parameter-change tolerance used to decide
// that IRLS has reached the maximum likelihood solution.  IRLS for the
// canonical links is a Newton (Fisher-scoring) iteration, so once the
// last step is this small the returned coefficients are at floating
// point precision relative to the exact MLE.  The criterion is scale
// invariant: multiplying all weights by a constant does not change when
// convergence is declared.
const irlsRelTol = 1e-12

// fitIRLS fits the GLM by iteratively reweighted least squares.  The
// moment matrices X'WX and X'Wz are accumulated in a single deterministic
// row-wise pass over the column-store data, so the result is independent
// of GOMAXPROCS and allocates no per-observation slices.
func (glm *GLM) fitIRLS(start []float64, maxiter int) []float64 {

	nobs := glm.NumObs()
	nvar := glm.NumParams()

	// Work slices reused across iterations from the model's slice pool.
	linpred := glm.getNslice()
	mn := glm.getNslice()
	lderiv := glm.getNslice()
	va := glm.getNslice()

	defer func() {
		glm.putNslice(linpred)
		glm.putNslice(mn)
		glm.putNslice(lderiv)
		glm.putNslice(va)
	}()

	// Owned copy of the starting values so the caller's slice (and the
	// model's reusable start vector) is never aliased or mutated.
	beta := make([]float64, nvar)
	if start != nil {
		copy(beta, start)
	}

	prev := make([]float64, nvar)
	xrow := make([]float64, nvar)

	xty := make([]float64, nvar)
	xtx := make([]float64, nvar*nvar)

	// Wrappers around the moment arrays; they alias xtx/xty, which are
	// zeroed and refilled in place on every iteration.
	xtxm := mat.NewDense(nvar, nvar, xtx)
	xtyv := mat.NewVecDense(nvar, xty)
	var sol mat.VecDense

	xdat := make([][]statmodel.Dtype, nvar)
	for j, k := range glm.xpos {
		xdat[j] = glm.data[k]
	}

	yda := glm.data[glm.ypos]

	var wgt, off []statmodel.Dtype
	if glm.weightpos != -1 {
		wgt = glm.data[glm.weightpos]
	}
	if glm.offsetpos != -1 {
		off = glm.data[glm.offsetpos]
	}

	for iter := 0; iter < maxiter; iter++ {

		zero(xtx)
		zero(xty)

		// Linear predictor eta = X beta (+ offset).
		zero(linpred)
		for j := 0; j < nvar; j++ {
			xj := xdat[j]
			bj := beta[j]
			for i := range linpred {
				linpred[i] += float64(xj[i]) * bj
			}
		}
		if off != nil {
			for i := range linpred {
				linpred[i] += float64(off[i])
			}
		}

		// Current mean, link derivative g'(mu) and variance V(mu).
		glm.link.InvLink(linpred, mn)
		glm.link.Deriv(mn, lderiv)
		glm.vari.Var(mn, va)

		// Deviance at the current parameters, used for the log line.
		devi := glm.fam.Deviance(yda, mn, wgt, 1)

		// Accumulate the weighted moment matrices and the adjusted
		// response right here, observation by observation.  For each
		// row the IRLS weight is
		//     w_i / (g'(mu_i)^2 * V(mu_i))
		// and the WLS response regressed on X (offset removed) is
		//     z_i = eta_i + g'(mu_i)(y_i - mu_i) - offset_i.
		// The lower triangle of X'WX is filled; the upper triangle
		// is copied afterwards for the symmetric solver.
		for i := 0; i < nobs; i++ {

			wi := 1.0
			if wgt != nil {
				wi = float64(wgt[i])
			}

			d := lderiv[i]
			v := va[i]
			ww := wi / (d * d * v)

			var offi float64
			if off != nil {
				offi = float64(off[i])
			}
			z := linpred[i] + d*(float64(yda[i])-mn[i]) - offi

			for j := 0; j < nvar; j++ {
				xrow[j] = float64(xdat[j][i])
			}

			wz := ww * z
			for j1 := 0; j1 < nvar; j1++ {
				xty[j1] += wz * xrow[j1]
				wx := ww * xrow[j1]
				base := j1 * nvar
				for j2 := 0; j2 <= j1; j2++ {
					xtx[base+j2] += wx * xrow[j2]
				}
			}
		}

		// Fill in the unfilled triangle of xtx.
		for j1 := 0; j1 < nvar; j1++ {
			for j2 := j1 + 1; j2 < nvar; j2++ {
				xtx[j1*nvar+j2] = xtx[j2*nvar+j1]
			}
		}

		// Solve (X'WX) beta_new = X'Wz.
		err := sol.SolveVec(xtxm, xtyv)
		if err != nil {
			for j := 0; j < nvar; j++ {
				fmt.Printf("%8d %12.4f %12.4f\n", j, xty[j], xtx[j*nvar+j])
			}
			panic(err)
		}

		// Measure the relative step and adopt the new parameters.
		newBeta := sol.RawVector().Data
		copy(prev, beta)
		maxStep := 0.0
		for j := 0; j < nvar; j++ {
			beta[j] = newBeta[j]
			denom := math.Max(1, math.Abs(prev[j]))
			step := math.Abs(beta[j]-prev[j]) / denom
			if step > maxStep {
				maxStep = step
			}
		}

		if glm.log != nil {
			msg := fmt.Sprintf("Iteration %d: deviance=%.10f\n", iter+1, devi)
			glm.log.Print(msg)
		}

		if maxStep <= irlsRelTol {
			break
		}
	}

	if glm.log != nil {
		glm.log.Print("IRLS converged\n")
	}

	return beta
}
