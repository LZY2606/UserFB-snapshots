// Command walsoak drives a WAL the way the TSDB head does: series and sample
// records are appended per scrape, and every few scrapes the head garbage
// collects old data, checkpoints the lower part of the WAL, truncates the
// checkpointed segments and drops older checkpoints. The process "crashes"
// (abandons the open WAL without closing it) at scripted points, replays the
// directory like the head does on startup, compares the recovered data with
// what was acknowledged, and keeps going on the recovered state.
//
// At the end it prints how many bytes ended up being written to the WAL
// directory per byte of record data handed to the WAL.
package main

import (
	"errors"
	"flag"
	"fmt"
	"io/fs"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"

	"github.com/prometheus/common/promslog"

	"github.com/prometheus/prometheus/model/labels"
	"github.com/prometheus/prometheus/tsdb/chunks"
	"github.com/prometheus/prometheus/tsdb/record"
	"github.com/prometheus/prometheus/tsdb/wlog"
	"github.com/prometheus/prometheus/util/compression"
)

type sample struct {
	t int64
	v float64
}

type series struct {
	lset    labels.Labels
	samples []sample
	retired bool
}

type sim struct {
	dir     string
	w       *wlog.WL
	rng     *rand.Rand
	segSz   int
	initial int

	head    map[chunks.HeadSeriesRef]*series // in-memory head
	acked   map[chunks.HeadSeriesRef]*series // everything acknowledged by Log
	nextRef chunks.HeadSeriesRef
	retired map[chunks.HeadSeriesRef]bool
	mint    int64 // mint of the last truncation whose checkpoint was written

	logical  int64
	physical int64
	sizes    map[string]int64

	problems []string
}

func (s *sim) scan() {
	seen := map[string]bool{}
	_ = filepath.WalkDir(s.dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return nil
		}
		fi, err := d.Info()
		if err != nil {
			return nil
		}
		seen[p] = true
		sz := fi.Size()
		prev, ok := s.sizes[p]
		switch {
		case !ok:
			s.physical += sz
		case sz >= prev:
			s.physical += sz - prev
		default:
			s.physical += sz
		}
		s.sizes[p] = sz
		return nil
	})
	for p := range s.sizes {
		if !seen[p] {
			delete(s.sizes, p)
		}
	}
}

func (s *sim) open() error {
	w, err := wlog.NewSize(nil, nil, s.dir, s.segSz, compression.Snappy)
	if err != nil {
		return err
	}
	s.w = w
	s.scan()
	return nil
}

func (s *sim) log(recs ...[]byte) error {
	for _, r := range recs {
		s.logical += int64(len(r))
	}
	err := s.w.Log(recs...)
	s.scan()
	return err
}

func (s *sim) problem(format string, args ...any) {
	s.problems = append(s.problems, fmt.Sprintf(format, args...))
}

// scrape appends one round of samples at time t, creating and retiring series.
func (s *sim) scrape(t int64, churn int) error {
	var enc record.Encoder
	var newSeries []record.RefSeries
	if len(s.head) == 0 || churn > 0 {
		n := churn
		if len(s.head) == 0 {
			n = s.initial
		}
		for i := 0; i < n; i++ {
			s.nextRef++
			lset := labels.FromStrings(
				"__name__", fmt.Sprintf("soak_metric_%d", int(s.nextRef)%37),
				"instance", fmt.Sprintf("node-%03d.example.internal:9100", int(s.nextRef)%211),
				"job", "node",
				"series", strconv.Itoa(int(s.nextRef)),
			)
			newSeries = append(newSeries, record.RefSeries{Ref: s.nextRef, Labels: lset})
		}
		// Retire as many old series as were created.
		var live []chunks.HeadSeriesRef
		for ref, sr := range s.head {
			if !sr.retired {
				live = append(live, ref)
			}
		}
		sort.Slice(live, func(i, j int) bool { return live[i] < live[j] })
		if len(newSeries) < len(live) {
			for i := 0; i < len(newSeries) && len(live) > 0; i++ {
				k := s.rng.Intn(len(live))
				s.head[live[k]].retired = true
				s.retired[live[k]] = true
				live = append(live[:k], live[k+1:]...)
			}
		}
		if err := s.log(enc.Series(newSeries, nil)); err != nil {
			return err
		}
		for _, ns := range newSeries {
			s.head[ns.Ref] = &series{lset: ns.Labels}
			s.acked[ns.Ref] = &series{lset: ns.Labels}
		}
	}
	var refs []chunks.HeadSeriesRef
	for ref, sr := range s.head {
		if !sr.retired {
			refs = append(refs, ref)
		}
	}
	sort.Slice(refs, func(i, j int) bool { return refs[i] < refs[j] })
	smpls := make([]record.RefSample, 0, len(refs))
	for _, ref := range refs {
		smpls = append(smpls, record.RefSample{Ref: ref, T: t, V: float64(s.rng.Intn(1 << 20))})
	}
	if err := s.log(enc.Samples(smpls, nil)); err != nil {
		return err
	}
	for _, sm := range smpls {
		s.head[sm.Ref].samples = append(s.head[sm.Ref].samples, sample{sm.T, sm.V})
		s.acked[sm.Ref].samples = append(s.acked[sm.Ref].samples, sample{sm.T, sm.V})
	}
	return nil
}

// truncate mirrors the head: GC in memory, then checkpoint the lower two thirds
// of the WAL, drop the checkpointed segments and the older checkpoints.
// stop names the step after which the process crashes ("" for none).
func (s *sim) truncate(mint int64, stop string) (crashed bool, err error) {
	for ref, sr := range s.head {
		i := sort.Search(len(sr.samples), func(i int) bool { return sr.samples[i].t >= mint })
		sr.samples = sr.samples[i:]
		if len(sr.samples) == 0 {
			delete(s.head, ref)
		}
	}
	if _, err := s.w.NextSegment(); err != nil {
		return false, err
	}
	s.scan()
	first, last, err := wlog.Segments(s.w.Dir())
	if err != nil {
		return false, err
	}
	last-- // Never consider the last segment for checkpoint.
	if last < 0 {
		return false, nil
	}
	last = first + (last-first)*2/3
	if last <= first {
		return false, nil
	}
	keep := func(id chunks.HeadSeriesRef) bool { return s.head[id] != nil }
	if _, err := wlog.Checkpoint(promslog.NewNopLogger(), s.w, first, last, keep, mint, false); err != nil {
		return false, fmt.Errorf("checkpoint: %w", err)
	}
	s.mint = mint
	s.scan()
	if stop == "checkpoint" {
		return true, nil
	}
	if err := s.w.Truncate(last + 1); err != nil {
		return false, fmt.Errorf("truncate: %w", err)
	}
	s.scan()
	if stop == "truncate" {
		return true, nil
	}
	if err := wlog.DeleteCheckpoints(s.w.Dir(), last); err != nil {
		return false, fmt.Errorf("delete checkpoints: %w", err)
	}
	s.scan()
	return false, nil
}

// replay rebuilds the head from the WAL directory the way the head does on startup.
func (s *sim) replay() (map[chunks.HeadSeriesRef]*series, int64, error) {
	minValid, ok, err := wlog.ReadMinValidTime(s.dir)
	if err != nil {
		return nil, 0, err
	}
	if !ok {
		minValid = -1 << 62
	}
	out := map[chunks.HeadSeriesRef]*series{}
	dec := record.NewDecoder(labels.NewSymbolTable(), promslog.NewNopLogger())
	read := func(rngs ...wlog.SegmentRange) error {
		rc, err := wlog.NewSegmentsRangeReader(rngs...)
		if err != nil {
			return err
		}
		defer rc.Close()
		r := wlog.NewReader(rc)
		for r.Next() {
			rec := r.Record()
			switch dec.Type(rec) {
			case record.Series:
				ss, err := dec.Series(rec, nil)
				if err != nil {
					return err
				}
				for _, x := range ss {
					if out[x.Ref] == nil {
						out[x.Ref] = &series{lset: x.Labels.Copy()}
					}
				}
			case record.Samples, record.SamplesV2:
				ss, err := dec.Samples(rec, nil)
				if err != nil {
					return err
				}
				for _, x := range ss {
					if x.T < minValid || out[x.Ref] == nil {
						continue
					}
					out[x.Ref].samples = append(out[x.Ref].samples, sample{x.T, x.V})
				}
			}
		}
		return r.Err()
	}
	startFrom := 0
	cpdir, idx, err := wlog.LastCheckpoint(s.dir)
	switch {
	case err == nil:
		if err := read(wlog.SegmentRange{Dir: cpdir, First: -1, Last: -1}); err != nil {
			return nil, 0, fmt.Errorf("read checkpoint: %w", err)
		}
		startFrom = idx + 1
	case !errors.Is(err, record.ErrNotFound):
		return nil, 0, err
	}
	_, last, err := wlog.Segments(s.dir)
	if err != nil {
		return nil, 0, err
	}
	if last >= startFrom {
		if err := read(wlog.SegmentRange{Dir: s.dir, First: startFrom, Last: last}); err != nil {
			return nil, 0, fmt.Errorf("read segments: %w", err)
		}
	}
	for ref, sr := range out {
		if len(sr.samples) == 0 {
			delete(out, ref)
		}
	}
	return out, minValid, nil
}

// crashAndRecover abandons the open WAL, replays it and checks the result.
func (s *sim) crashAndRecover(where string) error {
	got, minValid, err := s.replay()
	if err != nil {
		s.problem("%s: replay failed: %v", where, err)
		return err
	}
	if minValid != s.mint {
		s.problem("%s: recovered min valid time %d, last checkpointed mint %d", where, minValid, s.mint)
	}
	lost, resurrected, dup := 0, 0, 0
	for ref, a := range s.acked {
		var want []sample
		for _, x := range a.samples {
			if x.t >= s.mint {
				want = append(want, x)
			}
		}
		g := got[ref]
		have := map[int64]float64{}
		if g != nil {
			if !labels.Equal(g.lset, a.lset) {
				s.problem("%s: series %d recovered with labels %s, want %s", where, ref, g.lset, a.lset)
			}
			for _, x := range g.samples {
				if _, ok := have[x.t]; ok {
					dup++
				}
				have[x.t] = x.v
				if x.t < s.mint {
					resurrected++
				}
			}
		}
		for _, x := range want {
			if v, ok := have[x.t]; !ok || v != x.v {
				lost++
			}
		}
	}
	for ref := range got {
		if s.acked[ref] == nil {
			s.problem("%s: unknown series %d recovered", where, ref)
		}
	}
	if lost+resurrected+dup > 0 {
		s.problem("%s: %d acknowledged samples missing, %d samples older than the truncation point came back, %d duplicated", where, lost, resurrected, dup)
	}
	// Continue on the recovered state, like a restarted head.
	s.head = got
	for ref, sr := range s.head {
		sr.retired = s.retired[ref]
		sort.Slice(sr.samples, func(i, j int) bool { return sr.samples[i].t < sr.samples[j].t })
	}
	return s.open()
}

func main() {
	var (
		dir        = flag.String("dir", "", "WAL directory (default: a fresh temp dir)")
		seed       = flag.Int64("seed", 1, "random seed")
		steps      = flag.Int("steps", 600, "number of scrapes")
		churn      = flag.Int("churn", 12, "series replaced per scrape")
		truncEvery = flag.Int("trunc-every", 40, "scrapes between head truncations")
		window     = flag.Int("window", 60, "scrapes of data kept in the head after truncation")
		segKiB     = flag.Int("segment-kib", 256, "WAL segment size in KiB (multiple of 32)")
		nseries    = flag.Int("series", 1500, "active series per scrape")
		crashes    = flag.String("crash", "85:scrape,160:checkpoint,215:scrape,280:truncate,330:scrape,400:checkpoint,445:scrape", "comma separated crash points, e.g. 85:scrape,160:checkpoint,240:truncate")
	)
	flag.Parse()

	d := *dir
	if d == "" {
		tmp, err := os.MkdirTemp("", "walsoak-")
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		defer os.RemoveAll(tmp)
		d = filepath.Join(tmp, "wal")
	}
	s := &sim{
		dir: d, rng: rand.New(rand.NewSource(*seed)), segSz: *segKiB * 1024, initial: *nseries,
		head: map[chunks.HeadSeriesRef]*series{}, retired: map[chunks.HeadSeriesRef]bool{}, acked: map[chunks.HeadSeriesRef]*series{},
		mint: -1 << 62, sizes: map[string]int64{},
	}
	plan := map[int]string{}
	for _, c := range strings.Split(*crashes, ",") {
		if c == "" {
			continue
		}
		at, kind, _ := strings.Cut(c, ":")
		n, err := strconv.Atoi(at)
		if err != nil {
			fmt.Fprintln(os.Stderr, "bad -crash:", c)
			os.Exit(2)
		}
		plan[n] = kind
	}
	if err := s.open(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	fail := func(err error) {
		fmt.Fprintln(os.Stderr, "fatal:", err)
		for _, p := range s.problems {
			fmt.Println("PROBLEM", p)
		}
		os.Exit(1)
	}
	cps := 0
	for i := 1; i <= *steps; i++ {
		t := int64(i) * 15000
		c := *churn
		if err := s.scrape(t, c); err != nil {
			fail(err)
		}
		kind := plan[i]
		if i%*truncEvery == 0 {
			mint := t - int64(*window)*15000
			stop := ""
			if kind == "checkpoint" || kind == "truncate" {
				stop = kind
			}
			crashed, err := s.truncate(mint, stop)
			if err != nil {
				fail(err)
			}
			cps++
			if crashed {
				if err := s.crashAndRecover(fmt.Sprintf("crash after %s at scrape %d", kind, i)); err != nil {
					fail(err)
				}
				continue
			}
		}
		if kind == "scrape" {
			if err := s.crashAndRecover(fmt.Sprintf("crash after scrape %d", i)); err != nil {
				fail(err)
			}
		}
	}
	if err := s.w.Close(); err != nil {
		fail(err)
	}
	s.scan()
	if err := s.crashAndRecover("clean restart at the end"); err != nil {
		fail(err)
	}
	_ = s.w.Close()
	s.scan()

	fmt.Printf("scrapes=%d truncations=%d series_created=%d\n", *steps, cps, int(s.nextRef))
	fmt.Printf("record_bytes=%d written_bytes=%d write_amplification=%.3f\n", s.logical, s.physical, float64(s.physical)/float64(s.logical))
	for _, p := range s.problems {
		fmt.Println("PROBLEM", p)
	}
	if len(s.problems) > 0 {
		fmt.Printf("recovery problems: %d\n", len(s.problems))
		os.Exit(1)
	}
	fmt.Println("recovery problems: 0")
}
