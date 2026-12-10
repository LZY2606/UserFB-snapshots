package plot

import (
	"errors"
	"time"

	tsz "github.com/tsenart/go-tsz"
	"github.com/tsenart/vegeta/v12/lib/lttb"
)

// An in-memory timeSeries of points with high compression of
// both timestamps and values.  It's not safe for concurrent use.
type timeSeries struct {
	attack string
	label  string
	prev   uint64
	data   *tsz.Series
	len    int
}

func newTimeSeries(attack, label string) *timeSeries {
	return &timeSeries{
		attack: attack,
		label:  label,
		data:   tsz.New(0),
	}
}

var errMonotonicTimestamp = errors.New("timeseries: non monotonically increasing timestamp")

func (ts *timeSeries) add(t uint64, v float64) error {
	if ts.prev > t {
		return errMonotonicTimestamp
	}

	ts.data.Push(t, v)
	ts.prev = t
	ts.len++

	return nil
}

func (ts *timeSeries) iter() lttb.Iter {
	it := ts.data.Iter()
	return func(count int) ([]lttb.Point, error) {
		ps := make([]lttb.Point, 0, count)
		for i := 0; i < count && it.Next(); i++ {
			t, v := it.Values()
			ps = append(ps, lttb.Point{
				X: time.Duration(t * 1e6).Seconds(),
				Y: v,
			})
		}
		return ps, it.Err()
	}
}

// A run is a monotonically increasing sequence of points of a labeled
// time series belonging to a single input source. The offset shifts
// the run's timestamps so that points of different sources of the same
// attack share a common time base.
type run struct {
	ts     *timeSeries
	offset uint64 // in milliseconds
}

// mergeRuns returns an lttb.Iter which yields the points of all the given
// runs merged in increasing (timestamp, value) order. The merge order is
// fully determined by the points themselves, so it doesn't depend on the
// order the runs (and hence the input sources) are given in.
func mergeRuns(runs []run) lttb.Iter {
	type cursor struct {
		it     *tsz.Iter
		offset uint64 // in milliseconds
		t      uint64 // offset shifted, in milliseconds
		v      float64
		ok     bool
	}

	cursors := make([]cursor, 0, len(runs))
	for _, r := range runs {
		// No more points will be added to the run's series, so iterate
		// over its finished stream directly instead of paying for the
		// copy that tsz.Series.Iter makes.
		r.ts.data.Finish()
		it, _ := tsz.NewIterator(r.ts.data.Bytes())
		c := cursor{it: it, offset: r.offset}
		if c.it.Next() {
			t, v := c.it.Values()
			c.t, c.v, c.ok = t+c.offset, v, true
		}
		cursors = append(cursors, c)
	}

	return func(count int) ([]lttb.Point, error) {
		ps := make([]lttb.Point, 0, count)
		for i := 0; i < count; i++ {
			min := -1
			for j := range cursors {
				switch {
				case !cursors[j].ok:
				case min == -1,
					cursors[j].t < cursors[min].t,
					cursors[j].t == cursors[min].t && cursors[j].v < cursors[min].v:
					min = j
				}
			}

			if min == -1 {
				break
			}

			c := &cursors[min]
			ps = append(ps, lttb.Point{
				X: time.Duration(c.t * 1e6).Seconds(),
				Y: c.v,
			})

			if c.it.Next() {
				t, v := c.it.Values()
				c.t, c.v = t+c.offset, v
			} else {
				c.ok = false
			}
		}

		for _, c := range cursors {
			if err := c.it.Err(); err != nil {
				return ps, err
			}
		}

		return ps, nil
	}
}
