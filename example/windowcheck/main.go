// Command windowcheck replays recorded traffic shapes against a rolling-window
// breaker and compares what Counts() reports with a recount from the request log.
//
//	go run ./example/windowcheck              # default traffic shapes
//	go run ./example/windowcheck -seeds 200   # more shapes
//	go run ./example/windowcheck -resume      # first call after a quiet period
package main

import (
	"errors"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"sync"
	"time"

	"github.com/sony/gobreaker/v2"
)

var errBackend = errors.New("backend error")
var errCanceled = errors.New("canceled")

type result struct {
	age  int
	kind int // 0 success, 1 failure, 2 excluded
}

type pending struct {
	age     int
	outcome chan error
	done    chan struct{}
}

type report struct {
	seed     int
	valid    bool
	checks   int
	mismatch []string
}

// recount replays the results that are still inside the window, in the order
// they completed. lo holds the smallest acceptable consecutive counters: only
// results that completed after the latest success (resp. failure) are a run.
func recount(log []result, starts []int, cur, n int) (c, lo gobreaker.Counts) {
	for _, a := range starts {
		if cur-a < n {
			c.Requests++
		}
	}
	for _, r := range log {
		if cur-r.age >= n {
			continue
		}
		switch r.kind {
		case 0:
			c.TotalSuccesses++
			c.ConsecutiveSuccesses++
			c.ConsecutiveFailures = 0
		case 1:
			c.TotalFailures++
			c.ConsecutiveFailures++
			c.ConsecutiveSuccesses = 0
		case 2:
			c.TotalExclusions++
		}
	}
	lastS, lastF := -1, -1
	for i, r := range log {
		if r.kind == 0 {
			lastS = i
		} else if r.kind == 1 {
			lastF = i
		}
	}
	for i, r := range log {
		if cur-r.age >= n {
			continue
		}
		if r.kind == 0 && i > lastF {
			lo.ConsecutiveSuccesses++
		} else if r.kind == 1 && i > lastS {
			lo.ConsecutiveFailures++
		}
	}
	return c, lo
}

func agree(got, c, lo gobreaker.Counts) bool {
	if got.Requests != c.Requests || got.TotalSuccesses != c.TotalSuccesses ||
		got.TotalFailures != c.TotalFailures || got.TotalExclusions != c.TotalExclusions {
		return false
	}
	if got.ConsecutiveFailures > c.ConsecutiveFailures || got.ConsecutiveFailures < lo.ConsecutiveFailures {
		return false
	}
	if got.ConsecutiveSuccesses > c.ConsecutiveSuccesses || got.ConsecutiveSuccesses < lo.ConsecutiveSuccesses {
		return false
	}
	return got.ConsecutiveFailures == 0 || got.ConsecutiveSuccesses == 0
}

func runShape(seed int, period time.Duration, steps int) report {
	rep := report{seed: seed, valid: true}
	r := rand.New(rand.NewSource(int64(seed)))
	n := 2 + r.Intn(4)

	t0 := time.Now()
	cb := gobreaker.NewCircuitBreaker[bool](gobreaker.Settings{
		Name:         fmt.Sprintf("shape-%d", seed),
		Interval:     time.Duration(n) * period,
		BucketPeriod: period,
		ReadyToTrip:  func(gobreaker.Counts) bool { return false },
		IsExcluded:   func(err error) bool { return errors.Is(err, errCanceled) },
	})
	t1 := time.Now()

	cur := 0
	waitMid := func() {
		target := t1.Add(time.Duration(float64(period) * (float64(cur) + 0.5)))
		if d := time.Until(target); d > 0 {
			time.Sleep(d)
		}
	}
	inBucket := func() bool {
		lo := float64(period) * (float64(cur) + 0.1)
		hi := float64(period) * (float64(cur) + 0.9)
		e0 := float64(time.Since(t0))
		e1 := float64(time.Since(t1))
		return e1 >= lo && e0 <= hi
	}

	var log []result
	var starts []int
	var inflight []*pending
	waitMid()

	for step := 0; step < steps; step++ {
		switch op := r.Intn(20); {
		case op < 4:
			cur += 1 + r.Intn(2)
			waitMid()
		case op < 11:
			p := &pending{age: cur, outcome: make(chan error), done: make(chan struct{})}
			started := make(chan struct{})
			go func() {
				_, _ = cb.Execute(func() (bool, error) {
					close(started)
					err := <-p.outcome
					return err == nil, err
				})
				close(p.done)
			}()
			<-started
			if !inBucket() {
				rep.valid = false
			}
			starts = append(starts, cur)
			inflight = append(inflight, p)
		default:
			if len(inflight) == 0 {
				continue
			}
			i := r.Intn(len(inflight))
			p := inflight[i]
			inflight = append(inflight[:i], inflight[i+1:]...)
			k := r.Intn(20)
			kind := 0
			var err error
			if k >= 9 && k < 17 {
				kind, err = 1, errBackend
			} else if k >= 17 {
				kind, err = 2, errCanceled
			}
			p.outcome <- err
			<-p.done
			if !inBucket() {
				rep.valid = false
			}
			if cur-p.age < n {
				log = append(log, result{age: p.age, kind: kind})
			}
		}

		got := cb.Counts()
		want, lo := recount(log, starts, cur, n)
		rep.checks++
		if !agree(got, want, lo) {
			rep.mismatch = append(rep.mismatch, fmt.Sprintf("step %d bucket %d: Counts()=%+v replay=%+v run-floor=(S%d,F%d)",
				step, cur, got, want, lo.ConsecutiveSuccesses, lo.ConsecutiveFailures))
		}
	}
	for _, p := range inflight {
		p.outcome <- nil
		<-p.done
	}
	return rep
}

func resume() {
	ok := func() (bool, error) { return true, nil }
	for i := 0; i < 3; i++ {
		cb := gobreaker.NewCircuitBreaker[bool](gobreaker.Settings{
			Name:         "resume",
			Interval:     time.Second,
			BucketPeriod: 50 * time.Microsecond,
			ReadyToTrip:  func(gobreaker.Counts) bool { return false },
		})
		_, _ = cb.Execute(ok)
		time.Sleep(500 * time.Millisecond)
		start := time.Now()
		_, _ = cb.Execute(ok)
		fmt.Printf("first call after 500ms quiet: %v\n", time.Since(start))
	}
}

func main() {
	seeds := flag.Int("seeds", 40, "number of traffic shapes")
	first := flag.Int("first", 1, "first shape seed")
	steps := flag.Int("steps", 60, "operations per shape")
	period := flag.Duration("period", 40*time.Millisecond, "bucket period")
	doResume := flag.Bool("resume", false, "measure the first call after a quiet period")
	verbose := flag.Bool("v", false, "print every mismatch")
	flag.Parse()

	if *doResume {
		resume()
		return
	}

	reps := make([]report, *seeds)
	var wg sync.WaitGroup
	for i := 0; i < *seeds; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			reps[i] = runShape(*first+i, *period, *steps)
		}(i)
	}
	wg.Wait()

	bad, invalid := 0, 0
	for _, rep := range reps {
		if !rep.valid {
			invalid++
			continue
		}
		if len(rep.mismatch) > 0 {
			bad++
			fmt.Printf("shape %d: %d/%d reads disagree\n", rep.seed, len(rep.mismatch), rep.checks)
			lim := 2
			if *verbose {
				lim = len(rep.mismatch)
			}
			for j := 0; j < lim && j < len(rep.mismatch); j++ {
				fmt.Println("   ", rep.mismatch[j])
			}
		}
	}
	fmt.Printf("shapes=%d disagree=%d timing-skipped=%d\n", *seeds, bad, invalid)
	if bad > 0 {
		os.Exit(1)
	}
}
