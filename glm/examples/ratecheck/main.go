// ratecheck fits the same claim-frequency model three ways that should
// agree: on one row per policy, on the table aggregated into identical
// cells with the policy count as a frequency weight, and on a large
// premium-weighted book.  It prints the coefficients, the number of IRLS
// iterations and the time spent in Fit.
package main

import (
	"bytes"
	"fmt"
	"log"
	"math"
	"math/rand"
	"runtime"
	"strings"
	"time"

	"github.com/kshedden/statmodel/glm"
	"github.com/kshedden/statmodel/statmodel"
)

type policy struct {
	region, band int
	expo         float64
	claims       float64
}

func simulate(n int, seed int64) []policy {
	rng := rand.New(rand.NewSource(seed))
	regEff := []float64{0, 0.25, -0.3, 0.4}
	expos := []float64{0.25, 0.5, 1}
	ps := make([]policy, n)
	for i := range ps {
		p := policy{region: rng.Intn(4), band: rng.Intn(10), expo: expos[rng.Intn(3)]}
		mu := p.expo * math.Exp(-2.0+regEff[p.region]+0.08*float64(p.band))
		L, k, q := math.Exp(-mu), 0.0, 1.0
		for {
			q *= rng.Float64()
			if q < L {
				break
			}
			k++
		}
		p.claims = k
		ps[i] = p
	}
	return ps
}

func design(ps []policy, w []float64) (statmodel.Dataset, []string) {
	n := len(ps)
	cols := make([][]float64, 8)
	for j := range cols {
		cols[j] = make([]float64, n)
	}
	for i, p := range ps {
		cols[0][i] = p.claims
		cols[1][i] = 1
		if p.region > 0 {
			cols[1+p.region][i] = 1
		}
		cols[5][i] = float64(p.band)
		cols[6][i] = math.Log(p.expo)
		if w != nil {
			cols[7][i] = w[i]
		} else {
			cols[7][i] = 1
		}
	}
	names := []string{"claims", "icept", "reg1", "reg2", "reg3", "band", "logexpo", "w"}
	return statmodel.NewDataset(cols, names), []string{"icept", "reg1", "reg2", "reg3", "band"}
}

func fit(ds statmodel.Dataset, xn []string, weighted bool) ([]float64, int, time.Duration) {
	c := glm.DefaultConfig()
	c.Family = glm.NewFamily(glm.PoissonFamily)
	c.OffsetVar = "logexpo"
	if weighted {
		c.WeightVar = "w"
	}
	var buf bytes.Buffer
	c.Log = log.New(&buf, "", 0)
	m, err := glm.NewGLM(ds, "claims", xn, c)
	if err != nil {
		panic(err)
	}
	t0 := time.Now()
	r := m.Fit()
	return r.Params(), strings.Count(buf.String(), "Iteration"), time.Since(t0)
}

func maxDiff(a, b []float64) float64 {
	m := 0.0
	for j := range a {
		m = math.Max(m, math.Abs(a[j]-b[j]))
	}
	return m
}

func main() {
	ps := simulate(40009, 1)

	// one row per policy
	ds, xn := design(ps, nil)
	pRow, itRow, _ := fit(ds, xn, false)

	// identical policies collapsed into cells, weight = policy count
	cells := map[policy]float64{}
	var keys []policy
	for _, p := range ps {
		if cells[p] == 0 {
			keys = append(keys, p)
		}
		cells[p]++
	}
	w := make([]float64, len(keys))
	for i, k := range keys {
		w[i] = cells[k]
	}
	dsA, _ := design(keys, w)
	pAgg, itAgg, _ := fit(dsA, xn, true)

	fmt.Printf("per-policy rows : n=%-6d iters=%-3d coef=%.6f\n", len(ps), itRow, pRow)
	fmt.Printf("aggregated cells: n=%-6d iters=%-3d coef=%.6f\n", len(keys), itAgg, pAgg)
	fmt.Printf("max |coef diff| per-policy vs aggregated = %.3g\n", maxDiff(pRow, pAgg))

	// a book weighted by written premium
	big := simulate(100003, 2)
	rng := rand.New(rand.NewSource(3))
	pw := make([]float64, len(big))
	for i := range pw {
		pw[i] = 500 + 2500*rng.Float64()
	}
	dsB, _ := design(big, pw)
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	pB, itB, tB := fit(dsB, xn, true)
	runtime.ReadMemStats(&m1)
	dsU, _ := design(big, nil)
	_, itU, tU := fit(dsU, xn, false)
	fmt.Printf("premium-weighted: n=%-6d iters=%-3d fit=%v coef=%.6f\n", len(big), itB, tB.Round(time.Millisecond), pB)
	fmt.Printf("  heap allocated during Fit: %.1f MB in %d allocations\n",
		float64(m1.TotalAlloc-m0.TotalAlloc)/1e6, m1.Mallocs-m0.Mallocs)
	fmt.Printf("same book, unweighted: iters=%-3d fit=%v\n", itU, tU.Round(time.Millisecond))
}
