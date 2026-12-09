package glm

import (
	"fmt"
	"math"
	"runtime"
	"strings"
	"sync"

	"github.com/kshedden/statmodel/statmodel"
	"gonum.org/v1/gonum/mat"
)

const (
	// Maximum number of IRLS iterations.  IRLS is quadratically
	// convergent near the solution, so this is ample for any
	// well-conditioned data set.
	irlsMaxIter = 100

	// Relative tolerance on the IRLS parameter update.  A smaller
	// value gives a more precise solution but costs iterations.
	irlsTol = 1e-10

	// Observations are processed in blocks of this size when
	// accumulating the weighted moment matrices.  The block size is
	// a fixed constant so that the result does not depend on the
	// number of available CPUs.
	irlsBlock = 1024
)

func (glm *GLM) fitIRLS(start []float64, maxiter int) []float64 {

	linpred := glm.getNslice()
	mn := glm.getNslice()
	va := glm.getNslice()
	lderiv := glm.getNslice()
	irlsw := glm.getNslice()
	adjy := glm.getNslice()

	nvar := glm.NumParams()
	nobs := glm.NumObs()

	xdat := make([][]statmodel.Dtype, len(glm.xpos))
	for j, k := range glm.xpos {
		xdat[j] = glm.data[k]
	}

	// The moment matrices are accumulated into deterministic chunks
	// (see chunkPlan) and then reduced in a fixed order.  This keeps
	// the floating point result identical regardless of how many CPUs
	// are used.
	xp := newXprodWorkspace(nvar, nobs)

	xty := make([]float64, nvar)
	xtx := make([]float64, nvar*nvar)

	var params []float64
	if start == nil {
		params = make([]float64, nvar)
	} else {
		params = make([]float64, nvar)
		copy(params, start)
	}
	next := make([]float64, nvar)

	yda := glm.data[glm.ypos]

	var wgt, off []statmodel.Dtype
	if glm.weightpos != -1 {
		wgt = glm.data[glm.weightpos]
	}
	if glm.offsetpos != -1 {
		off = glm.data[glm.offsetpos]
	}

	// IRLS iterations
	for iter := 0; iter < maxiter; iter++ {

		zero(xty)
		zero(xtx)

		zero(linpred)
		for j := range xdat {
			xda := xdat[j]
			pj := params[j]
			for i := range linpred {
				linpred[i] += float64(xda[i]) * pj
			}
		}
		if off != nil {
			for i := range linpred {
				linpred[i] += float64(off[i])
			}
		}

		if iter == 0 {
			glm.startingMu(yda, mn)
		} else {
			glm.link.InvLink(linpred, mn)
		}

		glm.link.Deriv(mn, lderiv)
		glm.vari.Var(mn, va)

		devi := glm.fam.Deviance(yda, mn, wgt, 1)

		// Create weights for WLS
		if wgt != nil {
			for i := range yda {
				irlsw[i] = float64(wgt[i]) / (lderiv[i] * lderiv[i] * va[i])
			}
		} else {
			for i := range yda {
				irlsw[i] = 1 / (lderiv[i] * lderiv[i] * va[i])
			}
		}

		// Create an adjusted response for WLS
		if off == nil {
			for i := range yda {
				adjy[i] = linpred[i] + lderiv[i]*(float64(yda[i])-mn[i])
			}
		} else {
			for i := range yda {
				adjy[i] = linpred[i] + lderiv[i]*(float64(yda[i])-mn[i]) - float64(off[i])
			}
		}

		// Update the weighted moment matrices.  For large data sets, this is by far the
		// most expensive step.
		glm.xprod(xp, xdat, adjy, irlsw, xty, xtx)

		// Fill in the unfilled triangle of xtx
		for j1 := range xdat {
			for j2 := j1 + 1; j2 < nvar; j2++ {
				xtx[j1*nvar+j2] = xtx[j2*nvar+j1]
			}
		}

		// Solve the weighted least squares problem into the next
		// parameter vector.  Keeping the current and next
		// parameter vectors separate lets us measure the size of
		// the update before deciding whether to stop.
		xtxm := mat.NewDense(nvar, nvar, xtx)
		xtyv := mat.NewVecDense(nvar, xty)
		nparam := mat.NewVecDense(nvar, next)
		if err := nparam.SolveVec(xtxm, xtyv); err != nil {
			for j := 0; j < nvar; j++ {
				fmt.Printf("%8d %12.4f %12.4f\n", j, xty[j], xtx[j*nvar+j])
			}
			panic(err)
		}

		// The relative size of the step.  The scale of the
		// denominator makes the test invariant to both the
		// overall scale of the parameters and the scale of the
		// weights.
		var step float64
		for j := 0; j < nvar; j++ {
			d := math.Abs(next[j] - params[j])
			d /= 1 + math.Abs(next[j])
			if d > step {
				step = d
			}
		}

		params, next = next, params

		if iter > 0 && step < irlsTol {
			break
		}

		if glm.log != nil {
			msg := fmt.Sprintf("Iteration %d: deviance=%.10f\n", iter+1, devi)
			glm.log.Print(msg)
		}
	}

	if glm.log != nil {
		glm.log.Print("IRLS converged\n")
	}

	glm.putNslice(linpred)
	glm.putNslice(mn)
	glm.putNslice(va)
	glm.putNslice(lderiv)
	glm.putNslice(irlsw)
	glm.putNslice(adjy)

	return params
}

// xprodWorkspace holds the deterministic chunk decomposition used by
// xprod and hessXprod, along with the partial moment matrices and row
// buffers.  The workspace is allocated once per fit and reused across
// iterations.
type xprodWorkspace struct {
	nvar   int
	nchunk int
	plan   chunkPlan
	// Partial x'y values, nchunk×nvar.
	pxty []float64
	// Partial x'x values (lower triangle), nchunk×nvar×nvar.
	pxtx []float64
	// Row buffers, nchunk×nvar.
	rowbuf []float64
}

// numBlocks returns the number of fixed-size observation blocks
// needed to cover nobs observations.
func numBlocks(nobs int) int {
	if nobs <= 0 {
		return 1
	}
	return (nobs + irlsBlock - 1) / irlsBlock
}

// blockBounds returns the half-open observation range [lo, hi) covered
// by block b.
func blockBounds(nobs, b int) (int, int) {
	lo := b * irlsBlock
	hi := lo + irlsBlock
	if hi > nobs {
		hi = nobs
	}
	return lo, hi
}

// chunkPlan maps the fixed-size observation blocks onto a bounded
// number of accumulation chunks.  The plan depends only on the number
// of observations and the number of covariates, never on the number of
// CPUs, so the floating point reduction is reproducible.
type chunkPlan struct {
	nblock int
	nchunk int
}

// irlsChunkBytes bounds the memory used by the partial moment matrices.
const irlsChunkBytes = 4 << 20

func newChunkPlan(nobs, nvar int) chunkPlan {

	nblock := numBlocks(nobs)

	if nvar < 1 {
		return chunkPlan{nblock: nblock, nchunk: 1}
	}

	// Cap the size of the partial matrices.
	budget := int64(irlsChunkBytes) / (8 * int64(nvar) * int64(nvar))
	nchunk := nblock
	if int64(nchunk) > budget {
		nchunk = int(budget)
	}
	if nchunk < 1 {
		nchunk = 1
	}

	return chunkPlan{nblock: nblock, nchunk: nchunk}
}

// blocks returns the half-open range [lo, hi) of observation blocks
// that make up chunk c.
func (p chunkPlan) blocks(c int) (int, int) {
	return c * p.nblock / p.nchunk, (c + 1) * p.nblock / p.nchunk
}

// workers returns the number of worker goroutines to use.  This
// affects only how the work is scheduled, not the numerical result.
// The number of chunks has a fixed upper bound (see irlsChunkBytes), so
// the amount of parallelism is bounded even when the machine has many
// CPUs.
func workers(nchunk, minObs, nobs int) int {
	if nobs < minObs || nchunk < 2 {
		return 1
	}
	n := runtime.GOMAXPROCS(0)
	if n > nchunk {
		n = nchunk
	}
	if n < 1 {
		n = 1
	}
	return n
}

func newXprodWorkspace(nvar, nobs int) *xprodWorkspace {
	plan := newChunkPlan(nobs, nvar)
	nchunk := plan.nchunk
	return &xprodWorkspace{
		nvar:   nvar,
		nchunk: nchunk,
		plan:   plan,
		pxty:   make([]float64, nchunk*nvar),
		pxtx:   make([]float64, nchunk*nvar*nvar),
		rowbuf: make([]float64, nchunk*nvar),
	}
}

// xprod accumulates x'wz into xty and the lower triangle of x'wx into
// xtx.  The observations are split according to a deterministic plan
// and the partial results are reduced in a fixed order, so the result
// is independent of how much parallelism was used.
func (glm *GLM) xprod(xp *xprodWorkspace, xdat [][]statmodel.Dtype, adjy, irlsw, xty, xtx []float64) {

	nchunk := xp.nchunk
	nworker := workers(nchunk, glm.concurrentIRLS, len(adjy))

	if nworker == 1 {
		for c := 0; c < nchunk; c++ {
			glm.xprodChunk(xp, c, xdat, adjy, irlsw)
		}
	} else {
		var wg sync.WaitGroup
		for w := 0; w < nworker; w++ {
			lo := w * nchunk / nworker
			hi := (w + 1) * nchunk / nworker
			wg.Add(1)
			go func(lo, hi int) {
				defer wg.Done()
				for c := lo; c < hi; c++ {
					glm.xprodChunk(xp, c, xdat, adjy, irlsw)
				}
			}(lo, hi)
		}
		wg.Wait()
	}

	// Reduce the chunk contributions in a fixed order.
	nvar := xp.nvar
	for c := 0; c < nchunk; c++ {
		py := xp.pxty[c*nvar : (c+1)*nvar]
		for j := range xty {
			xty[j] += py[j]
		}
	}
	for c := 0; c < nchunk; c++ {
		px := xp.pxtx[c*nvar*nvar : (c+1)*nvar*nvar]
		for j := range xtx {
			xtx[j] += px[j]
		}
	}
}

// xprodChunk accumulates the contribution of chunk c.  Each chunk owns
// its partial matrix and row buffer, so chunks can be processed
// concurrently without synchronization.
func (glm *GLM) xprodChunk(xp *xprodWorkspace, c int, xdat [][]statmodel.Dtype, adjy, irlsw []float64) {

	nvar := xp.nvar
	nobs := len(adjy)

	blo, bhi := xp.plan.blocks(c)

	pxy := xp.pxty[c*nvar : (c+1)*nvar]
	pxx := xp.pxtx[c*nvar*nvar : (c+1)*nvar*nvar]
	row := xp.rowbuf[c*nvar : (c+1)*nvar]

	for j := range pxy {
		pxy[j] = 0
	}
	for j := range pxx {
		pxx[j] = 0
	}

	for b := blo; b < bhi; b++ {
		lo, hi := blockBounds(nobs, b)
		for i := lo; i < hi; i++ {
			for j := 0; j < nvar; j++ {
				row[j] = float64(xdat[j][i])
			}
			w := irlsw[i]
			wz := w * adjy[i]
			for j1 := 0; j1 < nvar; j1++ {
				x1 := row[j1]
				pxy[j1] += wz * x1
				wx := w * x1
				o := j1 * nvar
				for j2 := 0; j2 <= j1; j2++ {
					pxx[o+j2] += wx * row[j2]
				}
			}
		}
	}
}

func (glm *GLM) startingMu(y []statmodel.Dtype, mn []float64) {

	var q float64
	name := strings.ToLower(glm.fam.Name)
	if name == "binomial" {
		q = 0.5
	} else {
		for i := range y {
			q += float64(y[i])
		}
		q /= float64(len(y))
	}
	for i := range mn {
		mn[i] = (float64(y[i]) + q) / 2
		if mn[i] < 0.1 {
			mn[i] = 0.1
		}
	}
}
