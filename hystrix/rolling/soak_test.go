package rolling_test

import (
	"fmt"
	"math/rand"
	"runtime"
	"testing"
	"testing/synctest"
	"time"

	"github.com/afex/hystrix-go/hystrix/rolling"
)

// TestDashboardSoak replays a few dashboard situations on a virtual clock and
// prints what the stream would publish. It does not assert anything.
//
//	go test ./hystrix/rolling -run TestDashboardSoak -v
func TestDashboardSoak(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		// A dependency slowing down: every call takes 0.6s, then 6s.
		for _, d := range []time.Duration{600 * time.Millisecond, 6 * time.Second} {
			tm := rolling.NewTiming()
			for i := 0; i < 50; i++ {
				tm.Add(d)
				time.Sleep(20 * time.Millisecond)
			}
			fmt.Printf("slow dependency: every call %v -> mean=%dms p50=%dms p99=%dms\n",
				d, tm.Mean(), tm.Percentile(50), tm.Percentile(99))
		}

		// Traffic that stops, then the dashboard keeps polling once a second.
		tm := rolling.NewTiming()
		n := rolling.NewNumber()
		time.Sleep(500 * time.Millisecond)
		for s := 0; s < 5; s++ {
			for i := 0; i < 100; i++ {
				tm.Add(time.Duration(20+s) * time.Millisecond)
				n.Increment(1)
				time.Sleep(10 * time.Millisecond)
			}
		}
		stop := time.Now()
		for _, after := range []int{9, 10, 11, 59, 60, 61, 62} {
			time.Sleep(time.Until(stop.Add(time.Duration(after) * time.Second)))
			now := time.Now()
			fmt.Printf("%2ds after traffic stopped: requests=%v avg=%v p100=%dms mean=%dms\n",
				after, n.Sum(now), n.Avg(now), tm.Percentile(100), tm.Mean())
		}

		// A latency step: reads right after new calls arrive.
		tm = rolling.NewTiming()
		for i := 0; i < 20; i++ {
			tm.Add(10 * time.Millisecond)
		}
		_ = tm.Percentile(50)
		time.Sleep(300 * time.Millisecond)
		for i := 0; i < 80; i++ {
			tm.Add(400 * time.Millisecond)
		}
		fmt.Printf("20 calls at 10ms then 80 at 400ms, read 300ms later: p50=%dms mean=%dms\n",
			tm.Percentile(50), tm.Mean())

		// Retained heap of one Timing at 5000 calls/s.
		runtime.GC()
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		rng := rand.New(rand.NewSource(1))
		tm = rolling.NewTiming()
		for s := 0; s < 70; s++ {
			for i := 0; i < 5000; i++ {
				tm.Add(time.Duration(rng.ExpFloat64() * float64(30*time.Millisecond)))
				if i%500 == 499 {
					time.Sleep(100 * time.Millisecond)
					tm.Percentile(99)
					tm.Mean()
				}
			}
		}
		runtime.GC()
		runtime.ReadMemStats(&after)
		fmt.Printf("one Timing at 5000 calls/s after 70s: retained heap ~%.2f MiB, allocated %.1f MiB\n",
			float64(int64(after.HeapAlloc)-int64(before.HeapAlloc))/(1<<20),
			float64(after.TotalAlloc-before.TotalAlloc)/(1<<20))
		runtime.KeepAlive(tm)
	})
}
