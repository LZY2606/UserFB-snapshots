package glm

import (
	"fmt"
	"math"
	"math/rand"
	"testing"

	"github.com/kshedden/statmodel/statmodel"
)

// refProb is a plain representation of a GLM problem used by refFit, an
// independent IRLS implementation that serves as a reference for the
// numerically much more involved code under test.
type refProb struct {
	y    []float64
	x    [][]float64
	w    []float64
	off  []float64
	fam  FamilyType
	nvar int
}

func refFit(p *refProb) []float64 {

	pred := func(beta []float64, i int) float64 {
		var eta float64
		if p.off != nil {
			eta = p.off[i]
		}
		for j := 0; j < p.nvar; j++ {
			eta += beta[j] * p.x[j][i]
		}
		return eta
	}

	beta := make([]float64, p.nvar)
	var dev0 float64
	for iter := 0; iter < 400; iter++ {
		n := len(p.y)
		wt := make([]float64, n)
		var dev float64
		for i := 0; i < n; i++ {
			eta := pred(beta, i)
			var mu, lderiv, va float64
			switch p.fam {
			case PoissonFamily:
				mu = math.Exp(eta)
				lderiv = 1 / mu
				va = mu
				if p.y[i] > 0 {
					dev += 2 * p.w[i] * p.y[i] * math.Log(p.y[i]/mu)
				}
			case BinomialFamily:
				mu = 1 / (1 + math.Exp(-eta))
				lderiv = 1 / (mu * (1 - mu))
				va = mu * (1 - mu)
				dev -= 2 * p.w[i] * (p.y[i]*math.Log(mu) + (1-p.y[i])*math.Log(1-mu))
			case GaussianFamily:
				mu = eta
				lderiv = 1
				va = 1
				r := p.y[i] - mu
				dev += p.w[i] * r * r
			default:
				panic("unsupported family")
			}
			wt[i] = p.w[i] / (lderiv * lderiv * va)
		}
		if iter > 0 && math.Abs(dev-dev0) < 1e-14 {
			break
		}
		dev0 = dev

		xtx := make([][]float64, p.nvar)
		xty := make([]float64, p.nvar)
		for j := range xtx {
			xtx[j] = make([]float64, p.nvar)
		}
		for i := 0; i < n; i++ {
			eta := pred(beta, i)
			var z float64
			switch p.fam {
			case PoissonFamily:
				mu := math.Exp(eta)
				z = eta + (p.y[i]-mu)/mu
			case BinomialFamily:
				mu := 1 / (1 + math.Exp(-eta))
				z = eta + (p.y[i]-mu)/(mu*(1-mu))
			case GaussianFamily:
				z = p.y[i]
			}
			if p.off != nil {
				z -= p.off[i]
			}
			for j := 0; j < p.nvar; j++ {
				wz := wt[i] * z * p.x[j][i]
				xty[j] += wz
				for k := 0; k < p.nvar; k++ {
					xtx[j][k] += wt[i] * p.x[j][i] * p.x[k][i]
				}
			}
		}
		beta = solveGauss(xtx, xty)
	}
	return beta
}

func solveGauss(a [][]float64, y []float64) []float64 {
	n := len(y)
	m := make([][]float64, n)
	for i := range m {
		m[i] = make([]float64, n+1)
		copy(m[i], a[i])
		m[i][n] = y[i]
	}
	for c := 0; c < n; c++ {
		piv := c
		for r := c + 1; r < n; r++ {
			if math.Abs(m[r][c]) > math.Abs(m[piv][c]) {
				piv = r
			}
		}
		m[c], m[piv] = m[piv], m[c]
		for r := c + 1; r < n; r++ {
			f := m[r][c] / m[c][c]
			for k := c; k <= n; k++ {
				m[r][k] -= f * m[c][k]
			}
		}
	}
	b := make([]float64, n)
	for i := n - 1; i >= 0; i-- {
		s := m[i][n]
		for k := i + 1; k < n; k++ {
			s -= m[i][k] * b[k]
		}
		b[i] = s / m[i][i]
	}
	return b
}

func makeRefProb(data statmodel.Dataset, famType FamilyType, nvar int) *refProb {
	d := data.Data()
	names := data.Names()
	idx := func(name string) int {
		for i, n := range names {
			if n == name {
				return i
			}
		}
		return -1
	}
	p := &refProb{fam: famType, nvar: nvar}
	p.y = d[idx("y")]
	p.w = make([]float64, len(p.y))
	for i := range p.w {
		p.w[i] = 1
	}
	if i := idx("w"); i >= 0 {
		for k := range p.w {
			p.w[k] = d[i][k]
		}
	}
	if i := idx("off"); i >= 0 {
		p.off = d[i]
	}
	p.x = make([][]float64, nvar)
	for j := range p.x {
		p.x[j] = d[idx(fmt.Sprintf("x%d", j))]
	}
	return p
}

// relmax returns the largest relative difference between a and b.
func relmax(a, b []float64) float64 {
	var m float64
	for j := range a {
		d := math.Abs(a[j] - b[j])
		s := math.Max(math.Abs(b[j]), 1e-6)
		m = math.Max(m, d/s)
	}
	return m
}

// invTestData builds a data set for the three core families, with
// optional weight and offset variables, of the given size.
func invTestData(n int, famType FamilyType, off, weighted bool, seed int64) statmodel.Dataset {

	rnd := rand.New(rand.NewSource(seed))
	x := make([][]statmodel.Dtype, 4)
	for j := range x {
		x[j] = make([]statmodel.Dtype, n)
	}
	offv := make([]statmodel.Dtype, n)
	y := make([]statmodel.Dtype, n)
	w := make([]statmodel.Dtype, n)

	for i := 0; i < n; i++ {
		x[0][i] = 1
		x[1][i] = statmodel.Dtype(rnd.NormFloat64())
		x[2][i] = statmodel.Dtype(0.5 * rnd.NormFloat64())
		x[3][i] = statmodel.Dtype(rnd.NormFloat64())
		offv[i] = statmodel.Dtype(0.3 * rnd.NormFloat64())
		w[i] = statmodel.Dtype(1 + rnd.Intn(20))
		var eta float64
		for j := 0; j < 4; j++ {
			eta += 0.3 * float64(j-1) * float64(x[j][i])
		}
		if off {
			eta += float64(offv[i])
			eta = math.Max(-10, math.Min(10, eta))
		}
		switch famType {
		case PoissonFamily:
			v := math.Exp(eta)
			y[i] = statmodel.Dtype(math.Max(0, math.Floor(v+math.Sqrt(v)*rnd.NormFloat64()+0.5)))
		case BinomialFamily:
			if rnd.Float64() < 1/(1+math.Exp(-eta)) {
				y[i] = 1
			}
		case GaussianFamily:
			y[i] = statmodel.Dtype(eta + 0.4*rnd.NormFloat64())
		default:
			panic("unsupported family")
		}
	}

	data := [][]statmodel.Dtype{y, x[0], x[1], x[2], x[3]}
	names := []string{"y", "x0", "x1", "x2", "x3"}
	if off {
		data = append(data, offv)
		names = append(names, "off")
	}
	if weighted {
		data = append(data, w)
		names = append(names, "w")
	}
	return statmodel.NewDataset(data, names)
}

func invTestFit(t *testing.T, data statmodel.Dataset, famType FamilyType, off, weighted bool) []float64 {
	config := DefaultConfig()
	config.Family = NewFamily(famType)
	if off {
		config.OffsetVar = "off"
	}
	if weighted {
		config.WeightVar = "w"
	}
	g, err := NewGLM(data, "y", []string{"x0", "x1", "x2", "x3"}, config)
	if err != nil {
		t.Fatal(err)
	}
	return g.Fit().Params()
}

// TestExactMLE checks that Fit returns the exact maximum likelihood
// estimator for all three families, with and without weights and
// offsets, for both small and moderately large data sets.
func TestExactMLE(t *testing.T) {

	for _, famType := range []FamilyType{PoissonFamily, BinomialFamily, GaussianFamily} {
		for _, weighted := range []bool{false, true} {
			for _, off := range []bool{false, true} {
				for _, n := range []int{200, 4000} {
					for _, seed := range []int64{1, 2, 3} {
						data := invTestData(n, famType, off, weighted, seed)
						params := invTestFit(t, data, famType, off, weighted)
						ref := refFit(makeRefProb(data, famType, 4))
						if err := relmax(params, ref); !(err < 1e-6) {
							t.Fatalf("%s weighted=%v offset=%v n=%d seed=%d: relative error %g exceeds 1e-6",
								NewFamily(famType).Name, weighted, off, n, seed, err)
						}
					}
				}
			}
		}
	}
}

// expandWeights returns a new data set in which each observation is
// repeated w[i] times and the weights are set to one.
func expandWeights(data statmodel.Dataset) statmodel.Dataset {

	d := data.Data()
	names := data.Names()
	wpos := -1
	for j, name := range names {
		if name == "w" {
			wpos = j
		}
	}
	if wpos < 0 {
		panic("no weight variable")
	}

	// Drop the weight column.
	base := make([][]statmodel.Dtype, 0, len(d)-1)
	baseNames := make([]string, 0, len(names)-1)
	for j := range d {
		if j == wpos {
			continue
		}
		base = append(base, d[j])
		baseNames = append(baseNames, names[j])
	}

	ex := make([][]statmodel.Dtype, len(base))
	for i := 0; i < len(d[0]); i++ {
		rep := int(d[wpos][i])
		for j := range base {
			for k := 0; k < rep; k++ {
				ex[j] = append(ex[j], base[j][i])
			}
		}
	}
	return statmodel.NewDataset(ex, baseNames)
}

// scaleWeights multiplies the weight column by a constant so that the
// weights sum to target.  If target is zero, the weights are normalized
// to sum to one.
func scaleWeights(data statmodel.Dataset, target float64) statmodel.Dataset {

	d := data.Data()
	nd := make([][]statmodel.Dtype, len(d))
	copy(nd, d)
	w := make([]statmodel.Dtype, len(d[0]))
	var s float64
	for i := range w {
		s += d[len(d)-1][i]
	}
	if s == 0 {
		panic("zero total weight")
	}
	f := target / s
	if target == 0 {
		f = 1 / s
	}
	for i := range w {
		w[i] = statmodel.Dtype(float64(d[len(d)-1][i]) * f)
	}
	nd[len(nd)-1] = w
	return statmodel.NewDataset(nd, data.Names())
}

// shiftOffset adds a constant to the offset variable.
func shiftOffset(data statmodel.Dataset, c float64) statmodel.Dataset {

	d := data.Data()
	names := data.Names()
	nd := make([][]statmodel.Dtype, len(d))
	copy(nd, d)
	for j, name := range names {
		if name != "off" {
			continue
		}
		off := make([]statmodel.Dtype, len(d[j]))
		for i := range off {
			off[i] = statmodel.Dtype(float64(d[j][i]) + c)
		}
		nd[j] = off
	}
	return statmodel.NewDataset(nd, names)
}

func invTestEqual(t *testing.T, a, b []float64, what string) {
	t.Helper()
	if err := relmax(a, b); !(err < 1e-7) {
		t.Fatalf("%s: relative difference %g exceeds 1e-7\na=%v\nb=%v", what, err, a, b)
	}
}

// TestAggregatedVsExpanded checks that fitting aggregated data with
// frequency weights reproduces fitting the expanded data row by row.
func TestAggregatedVsExpanded(t *testing.T) {

	for _, famType := range []FamilyType{PoissonFamily, BinomialFamily, GaussianFamily} {
		for _, off := range []bool{false, true} {
			for _, n := range []int{300, 3000} {
				// The same underlying observations, once with a weight
				// column and once expanded by the weights.
				agg := invTestData(n, famType, off, true, 7)
				ex := expandWeights(agg)
				pexp := invTestFit(t, ex, famType, off, false)
				pagg := invTestFit(t, agg, famType, off, true)
				invTestEqual(t, pexp, pagg, fmt.Sprintf("%s offset=%v n=%d aggregated vs expanded",
					NewFamily(famType).Name, off, n))
			}
		}
	}
}

// TestWeightScaling checks that the fit does not change when all the
// weights are multiplied by a common constant, including the case
// where the weights are normalized to sum to one.
func TestWeightScaling(t *testing.T) {

	for _, famType := range []FamilyType{PoissonFamily, BinomialFamily, GaussianFamily} {
		for _, off := range []bool{false, true} {
			for _, n := range []int{300, 3000} {
				agg := invTestData(n, famType, off, true, 8)
				base := invTestFit(t, agg, famType, off, true)
				big := invTestFit(t, scaleWeights(agg, 12345), famType, off, true)
				invTestEqual(t, big, base, fmt.Sprintf("%s offset=%v n=%d scaled weights",
					NewFamily(famType).Name, off, n))
				norm := invTestFit(t, scaleWeights(agg, 0), famType, off, true)
				invTestEqual(t, norm, base, fmt.Sprintf("%s offset=%v n=%d normalized weights",
					NewFamily(famType).Name, off, n))
			}
		}
	}
}

// TestOffsetShift checks that adding a constant to the offset shifts
// only the intercept.
func TestOffsetShift(t *testing.T) {

	for _, famType := range []FamilyType{PoissonFamily, GaussianFamily} {
		for _, weighted := range []bool{false, true} {
			for _, n := range []int{300, 3000} {
				// The intercept is x0.  Shifting the offset by c shifts
				// the intercept in the opposite direction.
				for _, c := range []float64{0.5, 5.0, 50.0} {
					data := invTestData(n, famType, true, weighted, 9)
					base := invTestFit(t, data, famType, true, weighted)
					shifted := invTestFit(t, shiftOffset(data, c), famType, true, weighted)
					want := make([]float64, len(base))
					copy(want, base)
					want[0] -= c
					invTestEqual(t, shifted, want, fmt.Sprintf("%s weighted=%v n=%d offset shift %g",
						NewFamily(famType).Name, weighted, n, c))
				}
			}
		}
	}
}
