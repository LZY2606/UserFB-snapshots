package plot

import (
	"container/heap"
	"encoding/binary"
	"sort"
	"time"

	tsz "github.com/tsenart/go-tsz"
	"github.com/tsenart/vegeta/v12/lib/lttb"
)

// blockSize is the maximum number of points buffered before they are sorted
// and compressed into segments. Bounding the buffer keeps the uncompressed
// memory use of a series constant, independent of its length.
const blockSize = 16384

// maxSegmentGap is the largest gap, in nanoseconds, tolerated between two
// consecutive points of the same compressed segment. tsz stores the delta
// between consecutive timestamps as a 32 bit unsigned integer and the change
// between deltas as a 32 bit signed integer, so segments are split before a
// gap could overflow either of them.
const maxSegmentGap = 1 << 31

// A point in a timeSeries. t is the result timestamp in Unix nanoseconds, v is
// the result latency in milliseconds and seq is the result sequence number,
// used only to order points that share a timestamp.
type point struct {
	t   int64
	v   float64
	seq uint64
}

// A segment is a run of points compressed by tsz. base is the timestamp in
// Unix nanoseconds that the segment's decoded timestamps are relative to.
// raw is the compacted tsz stream and seqs holds the sequence numbers of the
// segment's points, delta encoded, so that points sharing a timestamp can be
// ordered the same way they were before compression.
type segment struct {
	base    int64
	last    int64 // timestamp of the last point pushed
	lastSeq int64
	first   point  // earliest point, for ordering without decompressing
	raw     []byte // compacted tsz stream
	seqs    []byte
}

// An attackOrigin tracks the timestamp, in Unix nanoseconds, that the X axis
// of all the series of one attack is relative to.
type attackOrigin struct {
	t   int64
	set bool
}

func (o *attackOrigin) observe(t int64) {
	if !o.set || t < o.t {
		o.t, o.set = t, true
	}
}

// An in-memory timeSeries of points. Points may be added in any order; they
// are sorted by timestamp lazily, when they are iterated over. Full buffers
// are compressed so that the series' memory use stays proportional to the
// compressed, rather than the raw, size of its data.
type timeSeries struct {
	attack string
	label  string
	origin *attackOrigin

	open   []point // buffered, not yet sorted
	segs   []segment
	len    int
	min    int64
	hasMin bool
}

func newTimeSeries(attack, label string, o *attackOrigin) *timeSeries {
	return &timeSeries{
		attack: attack,
		label:  label,
		origin: o,
		open:   make([]point, 0, blockSize),
	}
}

func (ts *timeSeries) add(t int64, v float64, seq uint64) error {
	if !ts.hasMin || t < ts.min {
		ts.min, ts.hasMin = t, true
	}
	ts.origin.observe(t)

	ts.open = append(ts.open, point{t: t, v: v, seq: seq})
	ts.len++

	if len(ts.open) == blockSize {
		ts.flush()
	}

	return nil
}

// flush sorts the buffered points and compresses them into segments.
func (ts *timeSeries) flush() {
	if len(ts.open) == 0 {
		return
	}

	sortPoints(ts.open)

	idx := -1
	var cur *tsz.Series
	compacting := make([]*tsz.Series, 0, len(ts.open)/16+1)
	for _, p := range ts.open {
		// Blocks are sorted independently, so a buffered point can precede the
		// last point pushed to the current segment. Such a point must open a
		// new segment: tsz requires strictly increasing timestamps.
		if idx < 0 || p.t < ts.segs[idx].last ||
			p.t-ts.segs[idx].last >= maxSegmentGap {
			// The base is deliberately one nanosecond before the first point:
			// tsz treats a zero relative timestamp as the start of a new
			// stream on every push, which corrupts segments whose first
			// timestamp repeats.
			ts.segs = append(ts.segs, segment{
				base:  p.t - 1,
				last:  p.t,
				first: p,
			})
			idx = len(ts.segs) - 1
			cur = tsz.New(0)
			compacting = append(compacting, cur)
		}
		cur.Push(uint64(p.t-ts.segs[idx].base), p.v)
		ts.segs[idx].last = p.t
		ts.segs[idx].seqs = binary.AppendVarint(
			ts.segs[idx].seqs, int64(p.seq)-ts.segs[idx].lastSeq)
		ts.segs[idx].lastSeq = int64(p.seq)
	}

	// Compact the compressed streams so that only their bytes, and not the
	// encoders' spare capacity, are retained.
	first := len(ts.segs) - len(compacting)
	for i, s := range compacting {
		s.Finish()
		ts.segs[first+i].raw = append([]byte(nil), s.Bytes()...)
	}

	// Reuse the buffer's capacity without retaining the flushed points.
	ts.open = ts.open[:0]
}

// sortPoints orders buffered points by timestamp and then by sequence number,
// reproducing the original sequence order for a single result file. Latency is
// the final tie break so that points from different files which happen to share
// a timestamp and sequence number (sequence numbers are per attack and restart
// in every file) are still ordered deterministically.
func sortPoints(ps []point) {
	sort.Slice(ps, func(i, j int) bool {
		a, b := ps[i], ps[j]
		if a.t != b.t {
			return a.t < b.t
		}
		if a.seq != b.seq {
			return a.seq < b.seq
		}
		return a.v < b.v
	})
}

// iter returns an iterator over the series' points in timestamp order. The
// returned value is meant to be consumed sequentially by lttb.Downsample.
func (ts *timeSeries) iter() lttb.Iter {
	ts.flush()

	base := ts.min
	if ts.origin != nil && ts.origin.set {
		base = ts.origin.t
	}

	h := make(pointHeap, 0, len(ts.segs))
	for i := range ts.segs {
		seg := &ts.segs[i]
		h = append(h, &pointCursor{
			seg:  seg,
			base: seg.base,
			seq:  seg.first.seq,
			t:    seg.first.t,
			v:    seg.first.v,
		})
	}
	heap.Init(&h)

	remaining := ts.len
	return func(count int) ([]lttb.Point, error) {
		// lttb may ask for more points than are left; don't size the buffer
		// for the request, as that allocation can be much larger than the
		// number of points actually returned.
		if count > remaining {
			count = remaining
		}

		ps := make([]lttb.Point, 0, count)
		for len(ps) < count && len(h) > 0 {
			c := h[0]
			ps = append(ps, lttb.Point{
				// Timestamps are truncated to millisecond precision.
				X: time.Duration((c.t - base) / 1e6 * 1e6).Seconds(),
				Y: c.v,
			})

			if c.next() {
				heap.Fix(&h, 0)
			} else {
				heap.Pop(&h)
			}
		}
		remaining -= len(ps)
		return ps, nil
	}
}

// A pointCursor exposes the current point of a compressed segment. Segments
// are decompressed lazily, when their first point is consumed, so that only
// the segments that are actually iterated over are ever cloned.
type pointCursor struct {
	seg     *segment
	it      *tsz.Iter
	base    int64
	started bool
	seqs    []byte // remaining delta encoded sequence numbers
	seq     uint64 // sequence number of the current point
	t       int64
	v       float64
}

func (c *pointCursor) next() bool {
	if !c.started {
		c.started = true
		// The tsz iterator decodes destructively, so it must work on a copy
		// in order to keep the segment's stream reusable.
		it, err := tsz.NewIterator(append([]byte(nil), c.seg.raw...))
		if err != nil {
			return false
		}
		c.it = it
		if !c.it.Next() { // The first point, already reported.
			return false
		}
		c.seqs = c.seg.seqs
		// Drop the first (already reported) sequence number.
		if _, read := binary.Varint(c.seqs); read > 0 {
			c.seqs = c.seqs[read:]
		}
	}

	if !c.it.Next() {
		return false
	}

	t, v := c.it.Values()
	if n, read := binary.Varint(c.seqs); read > 0 {
		c.seqs = c.seqs[read:]
		c.seq = uint64(int64(c.seq) + n)
	}
	c.t, c.v = c.base+int64(t), v
	return true
}

// A pointHeap is a min-heap of point cursors ordered by timestamp, sequence
// number and latency, which makes the iteration order independent of both
// insertion order and the order of the input files.
type pointHeap []*pointCursor

func (h pointHeap) Len() int { return len(h) }

func (h pointHeap) Less(i, j int) bool {
	if h[i].t != h[j].t {
		return h[i].t < h[j].t
	}
	if h[i].seq != h[j].seq {
		return h[i].seq < h[j].seq
	}
	return h[i].v < h[j].v
}

func (h pointHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }

func (h *pointHeap) Push(x any) { *h = append(*h, x.(*pointCursor)) }

func (h *pointHeap) Pop() any {
	old := *h
	n := len(old)
	x := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return x
}
