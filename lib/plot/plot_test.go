package plot

import (
	"bytes"
	"flag"
	"io"
	"math"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"testing"
	"time"

	"github.com/google/go-cmp/cmp"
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

// TestLabeledSeriesOutOfOrderTimestamp checks that results written in
// completion order, where a slow request can finish after later ones have
// already been recorded, are all kept and sorted by timestamp.
func TestLabeledSeriesOutOfOrderTimestamp(t *testing.T) {
	t.Parallel()

	s := newLabeledSeries(ErrorLabeler)
	const count = 100000

	began := time.Unix(0, 0)
	seq := uint64(0)
	// Both forward and backward completion order, with duplicate timestamps.
	for i := 0; i < count; i++ {
		var ts time.Duration
		if i%2 == 0 {
			ts = time.Duration(i) * time.Millisecond
		} else {
			ts = time.Duration(count-i) * time.Millisecond
		}
		r := vegeta.Result{
			Attack:    "attack",
			Seq:       seq,
			Timestamp: began.Add(ts),
			Latency:   time.Duration(i%997) * time.Millisecond,
		}
		seq++

		if err := s.add(&r); err != nil {
			t.Fatal(err)
		}
	}

	for label, ts := range s.series {
		ps, err := ts.iter()(ts.len)
		if err != nil {
			t.Fatalf("series %q: %v", label, err)
		}

		if have, want := len(ps), count; have != want {
			t.Errorf("series %q: missing points: have %d, want %d", label, have, want)
		}

		for i := 1; i < len(ps); i++ {
			if ps[i].X < ps[i-1].X {
				t.Fatalf("series %q: X not monotonically increasing at %d: %v < %v",
					label, i, ps[i].X, ps[i-1].X)
			}
		}
	}
}

// TestPlotMultiFile covers the distributed attack case: several result files
// with different start times and rates, results in completion order, and the
// requirement that the plot is independent of the order the files are added.
func TestPlotMultiFile(t *testing.T) {
	t.Parallel()

	began := time.Date(2026, 11, 3, 14, 0, 0, 0, time.UTC)
	hosts := []struct {
		name   string
		began  time.Time
		rate   time.Duration
		offset uint64
	}{
		{"checkout", began.Add(347 * time.Millisecond), 2 * time.Millisecond, 0},
		{"checkout", began.Add(20 * time.Millisecond), 1379 * time.Microsecond, 0},
		{"checkout", began.Add(276 * time.Millisecond), 1052 * time.Microsecond, 0},
	}
	const perHost = 20000

	files := make([][]vegeta.Result, len(hosts))
	for h, host := range hosts {
		rs := make([]vegeta.Result, perHost)
		for i := range rs {
			r := &rs[i]
			r.Attack = host.name
			r.Seq = uint64(i)
			r.Timestamp = host.began.Add(time.Duration(i) * host.rate)
			r.Latency = time.Duration((i*7919)%1000) * time.Millisecond
			if i%5 == 0 {
				r.Error = "Boom!"
			}
		}
		// Results are written in completion order, so the timestamps are
		// shuffled before they are added to the plot.
		for i := range rs {
			j := (i*2654435761 + 17) % len(rs)
			rs[i], rs[j] = rs[j], rs[i]
		}
		files[h] = rs
	}

	render := func(order []int, threshold int) []byte {
		p := New(Title("Test"), Downsample(threshold))
		for _, h := range order {
			for i := range files[h] {
				if err := p.Add(&files[h][i]); err != nil {
					t.Fatal(err)
				}
			}
		}
		p.Close()
		var b bytes.Buffer
		if _, err := p.WriteTo(&b); err != nil {
			t.Fatal(err)
		}
		return b.Bytes()
	}

	for _, threshold := range []int{0, 400} {
		want := render([]int{0, 1, 2}, threshold)
		for _, order := range [][]int{{2, 1, 0}, {1, 2, 0}, {2, 0, 1}} {
			if got := render(order, threshold); !bytes.Equal(got, want) {
				t.Errorf("threshold %d: plot depends on file order %v", threshold, order)
			}
		}
	}

	// With downsampling disabled every result must be plotted, sharing one
	// X axis origin per attack.
	p := New(Title("Test"), Downsample(0))
	for h := range files {
		for i := range files[h] {
			if err := p.Add(&files[h][i]); err != nil {
				t.Fatal(err)
			}
		}
	}
	dp, labels, err := p.data()
	if err != nil {
		t.Fatal(err)
	}
	if have, want := len(dp), len(hosts)*perHost; have != want {
		t.Errorf("missing points: have %d, want %d", have, want)
	}
	if have, want := labels[0], "Seconds"; have != want {
		t.Errorf("unexpected X label: have %q, want %q", have, want)
	}
	var latest float64
	for _, row := range dp {
		if row[0] < latest {
			t.Fatalf("X axis not sorted: %v after %v", row[0], latest)
		}
		latest = row[0]
	}
	// The earliest result across all files is the origin, so no X is negative.
	if dp[0][0] < 0 {
		t.Errorf("negative X: %v", dp[0][0])
	}
}

// TestPlotOriginPerAttack checks that the X axis of each attack starts at the
// earliest result of that attack, independently of the other attacks.
func TestPlotOriginPerAttack(t *testing.T) {
	t.Parallel()

	p := New(Downsample(0))
	began := time.Unix(0, 0)
	for i := 0; i < 10; i++ {
		for _, atk := range []struct {
			name   string
			offset time.Duration
		}{{"early", 0}, {"late", 5 * time.Second}} {
			r := vegeta.Result{
				Attack:    atk.name,
				Seq:       uint64(i),
				Timestamp: began.Add(atk.offset + time.Duration(i)*time.Second),
				Latency:   time.Second,
			}
			if err := p.Add(&r); err != nil {
				t.Fatal(err)
			}
		}
	}

	dp, labels, err := p.data()
	if err != nil {
		t.Fatal(err)
	}

	for i, label := range labels[1:] {
		var min float64
		found := false
		for _, row := range dp {
			if !math.IsNaN(row[i+1]) {
				if !found || row[0] < min {
					min, found = row[0], true
				}
			}
		}
		if !found || min != 0 {
			t.Errorf("attack %q: min X = %v, want 0", label, min)
		}
	}
}

// TestPlotWriteToRepeatable checks that rendering a plot more than once yields
// the same output, i.e. that iterating the compressed series does not consume
// or mutate it.
func TestPlotWriteToRepeatable(t *testing.T) {
	t.Parallel()

	p := New(Downsample(0))
	began := time.Unix(0, 0)
	for i := 0; i < 1000; i++ {
		r := vegeta.Result{
			Attack:    "attack",
			Seq:       uint64(i),
			Timestamp: began.Add(time.Duration(i) * time.Millisecond),
			Latency:   time.Duration(i+1) * time.Millisecond,
		}
		if err := p.Add(&r); err != nil {
			t.Fatal(err)
		}
	}

	var first bytes.Buffer
	if _, err := p.WriteTo(&first); err != nil {
		t.Fatal(err)
	}

	var second bytes.Buffer
	if _, err := p.WriteTo(&second); err != nil {
		t.Fatal(err)
	}

	if !bytes.Equal(first.Bytes(), second.Bytes()) {
		t.Errorf("repeated WriteTo differs: %d vs %d bytes", first.Len(), second.Len())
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
