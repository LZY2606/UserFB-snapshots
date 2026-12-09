// Copyright ©2026 The Gonum Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// featscreen is a small screening report for a weighted feature table: it
// prints the weighted correlation matrix summary, the principal component
// variances and the bytes allocated while computing them.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand/v2"
	"runtime"

	"gonum.org/v1/gonum/mat"
	"gonum.org/v1/gonum/stat"
)

func main() {
	n := flag.Int("n", 20000, "observations")
	d := flag.Int("d", 8, "features")
	offset := flag.Float64("offset", 0, "constant baseline added to every reading")
	unit := flag.Float64("unit", 1, "unit factor applied to the odd-numbered features")
	wsum := flag.Float64("wsum", 0, "rescale sample weights to this total (0 keeps raw weights)")
	seed := flag.Uint64("seed", 1, "random seed")
	flag.Parse()

	r := rand.New(rand.NewPCG(*seed, 3))
	x := mat.NewDense(*n, *d, nil)
	w := make([]float64, *n)
	var tot float64
	for i := 0; i < *n; i++ {
		f := r.NormFloat64()
		for j := 0; j < *d-1; j++ {
			x.Set(i, j, math.Round((0.8*f+r.NormFloat64()*(0.2+float64(j)/float64(*d)))*1024)/1024)
		}
		x.Set(i, *d-1, math.Round((x.At(i, 0)-x.At(i, 1)+0.02*r.NormFloat64())*1024)/1024)
		w[i] = 0.125 * (1 + math.Floor(r.Float64()*64))
		tot += w[i]
	}
	for i := 0; i < *n; i++ {
		for j := 0; j < *d; j++ {
			v := x.At(i, j) + *offset
			if j%2 == 1 {
				v *= *unit
			}
			x.Set(i, j, v)
		}
		if *wsum > 0 {
			w[i] *= *wsum / tot
		}
	}

	var ms0, ms1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&ms0)
	var corr mat.SymDense
	stat.CorrelationMatrix(&corr, x, w)
	var pc stat.PC
	ok := pc.PrincipalComponents(x, w)
	runtime.ReadMemStats(&ms1)

	nan := 0
	maxOff := 0.0
	for i := 0; i < *d; i++ {
		for j := i + 1; j < *d; j++ {
			v := corr.At(i, j)
			if math.IsNaN(v) {
				nan++
				continue
			}
			maxOff = math.Max(maxOff, math.Abs(v))
		}
	}
	fmt.Printf("rows=%d features=%d offset=%g unit=%g weight_total=%g\n", *n, *d, *offset, *unit, func() float64 {
		if *wsum > 0 {
			return *wsum
		}
		return tot
	}())
	fmt.Printf("corr: NaN entries=%d  max |off-diagonal|=%.15g  corr[0][1]=%.15g\n", nan, maxOff, corr.At(0, 1))
	if ok {
		v := pc.VarsTo(nil)
		fmt.Printf("pca: top variance=%.15g  smallest variance=%.15g\n", v[0], v[len(v)-1])
	} else {
		fmt.Println("pca: factorization failed")
	}
	fmt.Printf("bytes allocated=%d (input matrix %d bytes)\n", ms1.TotalAlloc-ms0.TotalAlloc, *n**d*8)
}
