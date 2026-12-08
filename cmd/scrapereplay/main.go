// Copyright The Prometheus Authors
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Command scrapereplay feeds recorded text-format scrapes through the
// expfmt text parser the way a network connection delivers them: in reads of
// varying size. Every delivery pattern is compared with parsing the same
// bytes in one piece, and the allocation count of a parse is reported.
//
//	go run ./cmd/scrapereplay [-patterns N] [-seed S] [-v] [files...]
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"runtime"
	"sort"

	dto "github.com/prometheus/client_model/go"
	"google.golang.org/protobuf/proto"

	"github.com/prometheus/common/expfmt"
	"github.com/prometheus/common/model"
)

// readsOf returns data in reads of the given sizes, cycling through them.
type readsOf struct {
	data  []byte
	sizes []int
	n     int
}

func (r *readsOf) Read(p []byte) (int, error) {
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	n := min(r.sizes[r.n%len(r.sizes)], len(p), len(r.data))
	r.n++
	copy(p, r.data[:n])
	r.data = r.data[n:]
	return n, nil
}

type result struct {
	mfs map[string]*dto.MetricFamily
	err error
}

func parse(r io.Reader) result {
	p := expfmt.NewTextParser(model.UTF8Validation)
	mfs, err := p.TextToMetricFamilies(r)
	return result{mfs, err}
}

func same(a, b result) bool {
	if (a.err == nil) != (b.err == nil) || (a.err != nil && a.err.Error() != b.err.Error()) {
		return false
	}
	if len(a.mfs) != len(b.mfs) {
		return false
	}
	for k, v := range a.mfs {
		if !proto.Equal(v, b.mfs[k]) {
			return false
		}
	}
	return true
}

func describe(r result) string {
	if r.err != nil {
		return "error: " + r.err.Error()
	}
	n := 0
	for _, mf := range r.mfs {
		n += len(mf.GetMetric())
	}
	return fmt.Sprintf("%d families, %d metrics", len(r.mfs), n)
}

func pattern(rng *rand.Rand, i int) []int {
	switch i {
	case 0:
		return []int{1 << 20}
	case 1:
		return []int{1}
	}
	sizes := make([]int, 1+rng.Intn(8))
	for j := range sizes {
		sizes[j] = 1 + rng.Intn(1500)
	}
	return sizes
}

func main() {
	patterns := flag.Int("patterns", 24, "number of read-size patterns per file")
	seed := flag.Int64("seed", 1, "seed for the read-size patterns")
	verbose := flag.Bool("v", false, "print every differing pattern")
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		files, _ = filepath.Glob("expfmt/testdata/scrape/*.prom")
		sort.Strings(files)
	}
	var totalBytes, totalAllocs uint64
	for _, f := range files {
		data, err := os.ReadFile(f)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		whole := parse(bytes.NewReader(data))
		rng := rand.New(rand.NewSource(*seed))
		differ := 0
		for i := 0; i < *patterns; i++ {
			sizes := pattern(rng, i)
			got := parse(&readsOf{data: data, sizes: sizes})
			if !same(whole, got) {
				differ++
				if *verbose {
					fmt.Printf("  %s reads=%v: %s\n", filepath.Base(f), sizes, describe(got))
				}
			}
		}

		sizes := []int{1448, 1448, 1448, 512, 1448, 97}
		parse(&readsOf{data: data, sizes: sizes})
		var before, after runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&before)
		parse(&readsOf{data: data, sizes: sizes})
		runtime.ReadMemStats(&after)
		allocs := after.Mallocs - before.Mallocs
		totalBytes += uint64(len(data))
		totalAllocs += allocs

		fmt.Printf("%-16s bytes=%-7d whole: %s\n", filepath.Base(f), len(data), describe(whole))
		fmt.Printf("%-16s differing_read_patterns=%d/%d allocs=%d allocs_per_byte=%.3f\n",
			"", differ, *patterns, allocs, float64(allocs)/float64(len(data)))
	}
	fmt.Printf("total bytes=%d allocs=%d allocs_per_byte=%.3f\n", totalBytes, totalAllocs, float64(totalAllocs)/float64(totalBytes))
}
