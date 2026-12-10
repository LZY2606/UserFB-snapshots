// perfbench is a local verification harness (not part of the library API).
// It reproduces the 100k-row premium-weighted Poisson + offset fit and
// reports wall time, process CPU time (rusage), and heap allocation
// bytes/count during Fit.
package main

import (
	"bytes"
	"fmt"
	"log"
	"math"
	"math/rand"
	"os"
	"runtime"
	"strconv"
	"syscall"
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

func design(ps []policy, w []float64) statmodel.Dataset {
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
	return statmodel.NewDataset(cols, names)
}

func rusageCPU() time.Duration {
	var ru syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &ru); err != nil {
		panic(err)
	}
	return time.Duration(ru.Utime.Sec)*time.Second + time.Duration(ru.Utime.Usec)*time.Microsecond +
		time.Duration(ru.Stime.Sec)*time.Second + time.Duration(ru.Stime.Usec)*time.Microsecond
}

func main() {
	if len(os.Args) > 1 {
		if n, err := strconv.Atoi(os.Args[1]); err == nil && n > 0 {
			runtime.GOMAXPROCS(n)
		}
	}

	big := simulate(100003, 2)
	rng := rand.New(rand.NewSource(3))
	pw := make([]float64, len(big))
	for i := range pw {
		pw[i] = 500 + 2500*rng.Float64()
	}
	dsB := design(big, pw)
	xn := []string{"icept", "reg1", "reg2", "reg3", "band"}

	c := glm.DefaultConfig()
	c.Family = glm.NewFamily(glm.PoissonFamily)
	c.OffsetVar = "logexpo"
	c.WeightVar = "w"
	var buf bytes.Buffer
	c.Log = log.New(&buf, "", 0)
	m, err := glm.NewGLM(dsB, "claims", xn, c)
	if err != nil {
		panic(err)
	}

	var m0 runtime.MemStats
	runtime.ReadMemStats(&m0)
	cpu0 := rusageCPU()
	t0 := time.Now()
	r := m.Fit()
	wall := time.Since(t0)
	cpu := rusageCPU() - cpu0
	var m1 runtime.MemStats
	runtime.ReadMemStats(&m1)

	iters := bytes.Count(buf.Bytes(), []byte("Iteration"))
	fmt.Printf("GOMAXPROCS=%d n=%d iters=%d wall=%s cpu=%s cpu/wall=%.2f\n",
		runtime.GOMAXPROCS(0), len(big), iters, wall.Round(time.Microsecond), cpu.Round(time.Microsecond),
		float64(cpu)/float64(wall))
	fmt.Printf("coef=%.12f\n", r.Params())
	fmt.Printf("allocBytes=%.1fMB allocCount=%d\n",
		float64(m1.TotalAlloc-m0.TotalAlloc)/1e6, m1.Mallocs-m0.Mallocs)
}
