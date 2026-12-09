package glm

import (
	"math"
	"math/rand"
	"runtime"
	"syscall"
	"testing"
	"time"

	"github.com/kshedden/statmodel/statmodel"
)

func cpuTimeNow() time.Duration {
	var ru syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &ru)
	return time.Duration(ru.Utime.Sec)*time.Second + time.Duration(ru.Utime.Usec)*time.Microsecond +
		time.Duration(ru.Stime.Sec)*time.Second + time.Duration(ru.Stime.Usec)*time.Microsecond
}

// benchData builds the monthly reconciliation data set: 100,000 rows of
// a weighted Poisson model with an offset and premiums in the thousands.
func benchData(n int) statmodel.Dataset {
	rnd := rand.New(rand.NewSource(2024))
	x := make([][]statmodel.Dtype, 3)
	for j := range x {
		x[j] = make([]statmodel.Dtype, n)
	}
	y := make([]statmodel.Dtype, n)
	offv := make([]statmodel.Dtype, n)
	w := make([]statmodel.Dtype, n)
	for i := 0; i < n; i++ {
		x[0][i] = 1
		x[1][i] = statmodel.Dtype(rnd.NormFloat64())
		x[2][i] = statmodel.Dtype(rnd.NormFloat64())
		offv[i] = statmodel.Dtype(math.Log(2000 + 1000*rnd.Float64()))
		w[i] = statmodel.Dtype(1000 + rnd.Intn(4000))
		eta := -1 + 0.2*float64(x[1][i]) - 0.1*float64(x[2][i]) + float64(offv[i])
		mu := math.Exp(eta)
		y[i] = statmodel.Dtype(math.Max(0, math.Floor(mu+math.Sqrt(mu)*rnd.NormFloat64()+0.5)))
	}
	return statmodel.NewDataset([][]statmodel.Dtype{y, x[0], x[1], x[2], offv, w},
		[]string{"y", "x0", "x1", "x2", "off", "w"})
}

// TestLargeWeightedPoissonBudget checks the performance budget for the
// typical large monthly reconciliation fit: CPU time, allocated bytes
// and the number of allocations.
func TestLargeWeightedPoissonBudget(t *testing.T) {

	if testing.Short() {
		t.Skip("skipping performance test in short mode")
	}

	const (
		maxCPU     = 150 * time.Millisecond
		maxAllocB  = 40 << 20
		maxAllocsN = 20000
	)

	data := benchData(100000)
	config := DefaultConfig()
	config.Family = NewFamily(PoissonFamily)
	config.OffsetVar = "off"
	config.WeightVar = "w"
	g, err := NewGLM(data, "y", []string{"x0", "x1", "x2"}, config)
	if err != nil {
		t.Fatal(err)
	}

	// Warm up, then measure a single fit.
	g.Fit()
	runtime.GC()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	c0 := cpuTimeNow()
	result := g.Fit()
	dur := cpuTimeNow() - c0
	runtime.ReadMemStats(&m1)

	allocs := m1.Mallocs - m0.Mallocs
	bytes := m1.TotalAlloc - m0.TotalAlloc

	t.Logf("CPU=%v (budget %v) allocations=%d (budget %d) bytes=%d (budget %d), params=%v",
		dur, maxCPU, allocs, maxAllocsN, bytes, maxAllocB, result.Params())

	if dur > maxCPU {
		t.Errorf("CPU time %v exceeds budget %v", dur, maxCPU)
	}
	if bytes > maxAllocB {
		t.Errorf("allocated %d bytes exceed budget %d", bytes, maxAllocB)
	}
	if allocs > maxAllocsN {
		t.Errorf("%d allocations exceed budget %d", allocs, maxAllocsN)
	}

}
