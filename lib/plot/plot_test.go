package plot

import (
	"bytes"
	"flag"
	"io"
	"math"
	"math/rand"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"sort"
	"testing"
	"time"

	"github.com/google/go-cmp/cmp"
	"github.com/google/go-cmp/cmp/cmpopts"
	vegeta "github.com/tsenart/vegeta/v12/lib"
	"github.com/tsenart/vegeta/v12/lib/lttb"
)

var update = flag.Bool("update", false, "Update .golden files")

func TestPlot(t *testing.T) {
	p := New(Title("TestPlot"), Downsample(400))

	rng := rand.New(rand.NewSource(0))
	zf := rand.NewZipf(rng, 3, 2, 1000)
	attacks := []string{"500QPS", "1000QPS", "2000QPS"}
	began := time.Now()
	for i := 0; i < 1e5; i++ {
		for _, attack := range attacks {
			r := vegeta.Result{
				Attack:    attack,
				Seq:       uint64(i),
				Timestamp: began.Add(time.Duration(i) * time.Millisecond),
				Latency:   time.Duration(zf.Uint64()) * time.Millisecond,
			}

			if err := p.Add(&r); err != nil {
				t.Fatal(err)
			}
		}
	}

	p.Close()

	var b bytes.Buffer
	if _, err := p.WriteTo(&b); err != nil {
		t.Fatal(err)
	}

	gp := filepath.Join("testdata", filepath.FromSlash(t.Name())+".golden.html")
	if *update {
		t.Logf("updating %q", gp)
		if err := os.WriteFile(gp, b.Bytes(), 0644); err != nil {
			t.Fatalf("failed to update %q: %s", gp, err)
		}
	}

	g, err := os.ReadFile(gp)
	if err != nil {
		t.Fatalf("failed reading %q: %s", gp, err)
	}

	if !bytes.Equal(b.Bytes(), g) {
		t.Log(b.String())
		t.Errorf("bytes do not match %q", gp)
	}
}

func TestLabeledSeries(t *testing.T) {
	t.Parallel()

	s := newLabeledSeries(ErrorLabeler)
	count := 500000
	want := map[string][]lttb.Point{}

	// test out of order adds
	began := time.Unix(0, 0)
	for i := count - 1; i >= 0; i-- {
		r := vegeta.Result{
			Attack:    "attack",
			Seq:       uint64(i),
			Timestamp: began.Add(time.Duration(i) * time.Millisecond),
			Latency:   time.Duration(rand.Intn(1000)) * time.Millisecond,
		}

		if i%2 == 0 {
			r.Error = "Boom!"
		}

		label := ErrorLabeler(&r)
		point := lttb.Point{
			X: r.Timestamp.Sub(began).Seconds(),
			Y: r.Latency.Seconds() * 1000,
		}

		want[label] = append(want[label], point)

		if err := s.add(&r); err != nil {
			t.Fatal(err)
		}
	}

	total := 0
	for label, ts := range s.series {
		total += ts.len

		t.Logf("series %q has %d points", label, ts.len)

		ps, err := ts.iter()(ts.len)
		if err != nil {
			t.Errorf("series %q: %v", label, err)
		}

		if have, want := len(ps), count/2; have != want {
			t.Errorf("missing points: have %d, want %d", have, want)
		}

		sort.Slice(want[label], func(i, j int) bool {
			return want[label][i].X < want[label][j].X
		})

		if diff := cmp.Diff(ps, want[label]); diff != "" {
			t.Error(diff)
		}
	}

	if have, want := total, count; have != want {
		t.Errorf("lost data points: have %d, want %d", have, want)
	}
}

// testSources returns result streams simulating independent load generation
// machines attacking the same targets: each stream has its own sequence
// number space and time base, a few seconds-slow requests, and its results
// ordered by completion time, as they would be in a results file.
func testSources(began time.Time, shift time.Duration) [][]vegeta.Result {
	rng := rand.New(rand.NewSource(0))
	params := []struct {
		attack string
		start  time.Duration
		period time.Duration
		count  int
	}{
		{"checkout", 0, time.Millisecond, 5000},
		{"checkout", 500 * time.Millisecond, 2 * time.Millisecond, 2500},
		{"checkout", time.Second, time.Millisecond, 3000},
		{"api", 250 * time.Millisecond, time.Millisecond, 1500},
	}

	sources := make([][]vegeta.Result, 0, len(params))
	for _, p := range params {
		rs := make([]vegeta.Result, 0, p.count)
		for i := 0; i < p.count; i++ {
			latency := time.Duration(rng.Intn(100)) * time.Millisecond
			if i%997 == 0 {
				latency += 3 * time.Second // slow request
			}

			r := vegeta.Result{
				Attack:    p.attack,
				Seq:       uint64(i),
				Timestamp: began.Add(shift + p.start + time.Duration(i)*p.period),
				Latency:   latency,
			}
			if i%13 == 0 {
				r.Error = "boom"
			}
			rs = append(rs, r)
		}

		// results are written to a file in completion order
		sort.Slice(rs, func(i, j int) bool { return rs[i].End().Before(rs[j].End()) })
		sources = append(sources, rs)
	}

	return sources
}

func plotFromSources(t *testing.T, sources [][]vegeta.Result, order []int, threshold int) *Plot {
	t.Helper()

	p := New(Title("test"), Downsample(threshold))
	for _, i := range order {
		p.NewSource()
		for j := range sources[i] {
			if err := p.Add(&sources[i][j]); err != nil {
				t.Fatal(err)
			}
		}
	}
	p.Close()

	return p
}

func TestPlotSourcesMerge(t *testing.T) {
	t.Parallel()

	began := time.Now()
	sources := testSources(began, 0)

	p := plotFromSources(t, sources, []int{0, 1, 2, 3}, 0)
	data, labels, err := p.data()
	if err != nil {
		t.Fatal(err)
	}

	// the earliest request of each attack across all sources
	origin := map[string]time.Time{}
	for _, source := range sources {
		for i := range source {
			r := &source[i]
			if b, ok := origin[r.Attack]; !ok || r.Timestamp.Before(b) {
				origin[r.Attack] = r.Timestamp
			}
		}
	}

	// every single result of every source shows up exactly once,
	// at its millisecond-precision offset from the origin of its attack
	type xy struct{ x, y float64 }
	want := map[string]map[xy]int{}
	for _, source := range sources {
		for i := range source {
			r := &source[i]
			label := r.Attack + ": " + ErrorLabeler(r)
			ms := uint64(r.Timestamp.Sub(origin[r.Attack])) / 1e6
			p := xy{time.Duration(ms * 1e6).Seconds(), r.Latency.Seconds() * 1000}
			if want[label] == nil {
				want[label] = map[xy]int{}
			}
			want[label][p]++
		}
	}

	seen := 0
	for _, row := range data {
		for j := 1; j < len(row); j++ {
			if math.IsNaN(row[j]) {
				continue
			}
			label := labels[j]
			p := xy{row[0], row[j]}
			if want[label][p] == 0 {
				t.Errorf("unexpected point %v in series %q", p, label)
				continue
			}
			want[label][p]--
			seen++
		}
	}

	total := 0
	for label, points := range want {
		for p, missing := range points {
			if missing != 0 {
				t.Errorf("series %q: %d occurrences of point %v are missing", label, missing, p)
			}
			total += missing
		}
	}
	if total != 0 {
		t.Errorf("missing %d points in total", total)
	}

	wantTotal := 0
	for _, source := range sources {
		wantTotal += len(source)
	}
	if seen != wantTotal {
		t.Errorf("plotted %d points, want %d", seen, wantTotal)
	}
}

func TestPlotSourcesDeterminism(t *testing.T) {
	t.Parallel()

	began := time.Now()
	base := testSources(began, 0)
	shifted := testSources(began, 37*time.Second)

	// with and without downsampling
	for _, threshold := range []int{0, 100} {
		reference := plotFromSources(t, base, []int{0, 1, 2, 3}, threshold)
		reordered := plotFromSources(t, base, []int{3, 2, 1, 0}, threshold)
		shifted := plotFromSources(t, shifted, []int{2, 0, 3, 1}, threshold)

		data, labels, err := reference.data()
		if err != nil {
			t.Fatal(err)
		}

		for name, p := range map[string]*Plot{"reordered": reordered, "shifted": shifted} {
			gotData, gotLabels, err := p.data()
			if err != nil {
				t.Fatal(err)
			}

			if diff := cmp.Diff(labels, gotLabels); diff != "" {
				t.Errorf("threshold %d: %s labels differ (-want +got):\n%s", threshold, name, diff)
			}
			if diff := cmp.Diff(data, gotData, cmpopts.EquateNaNs()); diff != "" {
				t.Errorf("threshold %d: %s data differs (-want +got):\n%s", threshold, name, diff)
			}
		}
	}
}

func TestPlotMemory(t *testing.T) {
	// Three sources of 300k results each, same rate and start time,
	// plotted with the default downsampling threshold: the live heap
	// must stay well below what the old, buffering implementation
	// needed, so that plotting on memory constrained machines with
	// aggressive GC settings doesn't get the process OOM killed.
	p := New(Title("Vegeta Plot"), Downsample(4000), Label(ErrorLabeler))

	began := time.Now()
	rng := rand.New(rand.NewSource(0))

	var r vegeta.Result
	for s := 0; s < 3; s++ {
		p.NewSource()
		for i := 0; i < 300000; i++ {
			latency := time.Duration(rng.Int63n(int64(100 * time.Millisecond)))
			if i%49999 == 0 {
				latency += 3 * time.Second // slow request
			}

			r = vegeta.Result{
				Attack:    "checkout",
				Seq:       uint64(i),
				Timestamp: began.Add(time.Duration(i) * time.Millisecond),
				Latency:   latency,
			}
			if i%17 == 0 {
				r.Error = "boom"
			} else {
				r.Error = ""
			}

			if err := p.Add(&r); err != nil {
				t.Fatal(err)
			}
		}
	}

	p.Close()

	if _, err := p.WriteTo(io.Discard); err != nil {
		t.Fatal(err)
	}

	debug.FreeOSMemory()

	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	runtime.KeepAlive(p)

	t.Logf("heap in use after plotting 900k results: %.2f MB", float64(m.HeapAlloc)/(1<<20))
	if limit := uint64(19 << 20); m.HeapAlloc > limit {
		t.Errorf("heap in use is %.2f MB, want less than %.2f MB",
			float64(m.HeapAlloc)/(1<<20), float64(limit)/(1<<20))
	}
}

func BenchmarkPlot(b *testing.B) {
	b.StopTimer()
	// Build result set
	rs := make(vegeta.Results, 50000000)
	for began, i := time.Now(), 0; i < cap(rs); i++ {
		rs[i] = vegeta.Result{
			Attack:    "foo",
			Code:      uint16(i % 600),
			Latency:   50 * time.Millisecond,
			Timestamp: began.Add(time.Duration(i) * 50 * time.Millisecond),
		}
		if i%5 == 0 {
			rs[i].Error = "Error"
		}
	}

	plot := New(
		Title("Vegeta Plot"),
		Downsample(5000),
		Label(ErrorLabeler),
	)

	b.Run("Add", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			_ = plot.Add(&rs[i%len(rs)])
		}
	})

	b.Run("WriteTo", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			_, _ = plot.WriteTo(io.Discard)
		}
	})
}
