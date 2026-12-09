// Package topk implements the Filtered Space-Saving TopK streaming algorithm
/*

The original Space-Saving algorithm:
https://icmi.cs.ucsb.edu/research/tech_reports/reports/2005-23.pdf

The Filtered Space-Saving enhancement:
http://www.l2f.inesc-id.pt/~fmmb/wiki/uploads/Work/misnis.ref0a.pdf

This implementation follows the algorithm of the FSS paper, but not the
suggested implementation.  Specifically, we use a heap instead of a sorted list
of monitored items, and since we are also using a map to provide O(1) access on
update also don't need the c_i counters in the hash table.

Licensed under the MIT license.

*/
package topk

import (
	"bytes"
	"encoding/gob"
	"errors"
	"io"
	"sort"

	"github.com/dgryski/go-sip13"
)

// Element is a TopK item
type Element struct {
	Key   string
	Count int
	Error int
}

type elementsByCountDescending []Element

func (elts elementsByCountDescending) Len() int { return len(elts) }
func (elts elementsByCountDescending) Less(i, j int) bool {
	return (elts[i].Count > elts[j].Count) || (elts[i].Count == elts[j].Count && elts[i].Key < elts[j].Key)
}
func (elts elementsByCountDescending) Swap(i, j int) { elts[i], elts[j] = elts[j], elts[i] }

// keys is the monitored-counter summary.
//
// counters holds the counter slots; a slot is created when a key first wins a
// free position and is reused in place whenever the heap minimum is replaced.
// The map maps a key to its stable slot, so heap permutations never touch the
// map.  order is the min-heap of slot indices (ordered by the counter values)
// and pos maps each slot back to its current position in order.
type keys struct {
	m        map[string]int
	counters []Element
	order    []int
	pos      []int
}

// heapLess compares the counters at two heap positions.  The smallest Count
// sits at the root; ties are broken by the largest Error so the counter with
// the widest uncertainty is evicted first.
func (tk *keys) heapLess(i, j int) bool {
	a := tk.counters[tk.order[i]]
	b := tk.counters[tk.order[j]]
	return (a.Count < b.Count) || (a.Count == b.Count && a.Error > b.Error)
}

// heapSwap exchanges two heap positions and updates the slot -> position map.
// Only integers move: the key -> slot map is unaffected by heap reordering.
func (tk *keys) heapSwap(i, j int) {
	si := tk.order[i]
	sj := tk.order[j]
	tk.order[i], tk.order[j] = sj, si
	tk.pos[sj] = i
	tk.pos[si] = j
}

func (tk *keys) heapSiftUp(i int) {
	for i > 0 {
		parent := (i - 1) / 2
		if !tk.heapLess(i, parent) {
			return
		}
		tk.heapSwap(parent, i)
		i = parent
	}
}

// heapSiftDown moves the slot at heap position i toward the leaves and reports
// whether it moved.
func (tk *keys) heapSiftDown(i int) bool {
	n := len(tk.order)
	root := i
	for {
		child := 2*i + 1
		if child >= n || child < 0 {
			break
		}
		if child+1 < n && tk.heapLess(child+1, child) {
			child++
		}
		if !tk.heapLess(child, i) {
			break
		}
		tk.heapSwap(i, child)
		i = child
	}
	return i != root
}

// heapFix re-establishes the heap ordering after the counter at position i
// changed its value.
func (tk *keys) heapFix(i int) {
	if !tk.heapSiftDown(i) {
		tk.heapSiftUp(i)
	}
}

// pushSlot appends a new counter in a fresh slot and inserts its slot into the
// heap.  Everything is typed and pre-sized, so filling the counter table
// performs no allocations beyond the preallocated backing arrays.
func (tk *keys) pushSlot(e Element) {
	slot := len(tk.counters)
	tk.counters = append(tk.counters, e)
	tk.m[e.Key] = slot

	heapPos := len(tk.order)
	tk.order = append(tk.order, slot)
	tk.pos = append(tk.pos, heapPos)
	tk.heapSiftUp(heapPos)
}

// Stream calculates the TopK elements for a stream
type Stream struct {
	n      int
	k      keys
	alphas []int
}

// New returns a Stream estimating the top n most frequent elements
func New(n int) *Stream {
	return &Stream{
		n: n,
		k: keys{
			m:        make(map[string]int, n),
			counters: make([]Element, 0, n),
			order:    make([]int, 0, n),
			pos:      make([]int, 0, n),
		},
		alphas: make([]int, n*6), // 6 is the multiplicative constant from the paper
	}
}

func reduce(x uint64, n int) uint32 {
	return uint32(uint64(uint32(x)) * uint64(n) >> 32)
}

// Insert adds an element to the stream to be tracked.  count is the weight of
// this record (its byte count for the gateway accounting).  It returns an
// estimation for the just inserted element whose [Count-Error, Count]
// interval always contains the element's exact cumulative weight.
func (s *Stream) Insert(x string, count int) Element {

	xhash := reduce(sip13.Sum64Str(0, 0, x), len(s.alphas))

	// are we tracking this element?
	if slot, ok := s.k.m[x]; ok {
		s.k.counters[slot].Count += count
		e := s.k.counters[slot]
		s.k.heapFix(s.k.pos[slot])
		return e
	}

	// can we track more elements?
	if len(s.k.counters) < s.n {
		// there is free space
		e := Element{Key: x, Count: count}
		s.k.pushSlot(e)
		return e
	}

	rootSlot := s.k.order[0]
	minCount := s.k.counters[rootSlot].Count

	// Filtered path: the hash bucket's accumulated floor plus this record's
	// weight stays below the smallest monitored counter, so the record is not
	// worth a counter.  The comparison must use the record weight: a single
	// very large weighted record must not be absorbed by a unit-style probe.
	if s.alphas[xhash]+count < minCount {
		e := Element{
			Key:   x,
			Error: s.alphas[xhash],
			Count: s.alphas[xhash] + count,
		}
		s.alphas[xhash] += count
		return e
	}

	// replace the current minimum element
	minKey := s.k.counters[rootSlot].Key

	mkhash := reduce(sip13.Sum64Str(0, 0, minKey), len(s.alphas))
	s.alphas[mkhash] = minCount

	e := Element{
		Key:   x,
		Error: s.alphas[xhash],
		Count: s.alphas[xhash] + count,
	}
	s.k.counters[rootSlot] = e

	// we're no longer monitoring minKey; x reuses the root slot
	delete(s.k.m, minKey)
	s.k.m[x] = rootSlot

	// the counter at heap position 0 changed
	s.k.heapFix(0)
	return e
}

// Keys returns the current estimates for the most frequent elements
func (s *Stream) Keys() []Element {
	elts := make([]Element, len(s.k.order))
	for i, slot := range s.k.order {
		elts[i] = s.k.counters[slot]
	}
	sort.Sort(elementsByCountDescending(elts))
	return elts
}

// Estimate returns an estimate for the item x
func (s *Stream) Estimate(x string) Element {
	xhash := reduce(sip13.Sum64Str(0, 0, x), len(s.alphas))

	// are we tracking this element?
	if slot, ok := s.k.m[x]; ok {
		return s.k.counters[slot]
	}
	count := s.alphas[xhash]
	return Element{
		Key:   x,
		Error: count,
		Count: count,
	}
}

// legacySnapshot renders the summary in the historical gob layout: the
// Elements in heap order and a map from key to heap position.  Checkpoints
// written by older versions use exactly that layout.
func (s *Stream) legacySnapshot() (map[string]int, []Element) {
	elts := make([]Element, len(s.k.order))
	m := make(map[string]int, len(s.k.m))
	for heapPos, slot := range s.k.order {
		elts[heapPos] = s.k.counters[slot]
	}
	for key, slot := range s.k.m {
		m[key] = s.k.pos[slot]
	}
	return m, elts
}

// GobEncode serializes the stream.  The first four values keep the historical
// wire layout (n, key->heap-index map, heap-ordered Elements, alpha buckets,
// same concrete types and order), so checkpoints written by older versions
// are readable and checkpoints written here are readable by older versions.
// The trailing values carry the stable-slot index heap so a new decoder can
// restore the exact in-memory state.
func (s *Stream) GobEncode() ([]byte, error) {
	buf := bytes.Buffer{}
	enc := gob.NewEncoder(&buf)

	legacyM, legacyElts := s.legacySnapshot()

	if err := enc.Encode(s.n); err != nil {
		return nil, err
	}
	if err := enc.Encode(legacyM); err != nil {
		return nil, err
	}
	if err := enc.Encode(legacyElts); err != nil {
		return nil, err
	}
	if err := enc.Encode(s.alphas); err != nil {
		return nil, err
	}
	// Internal index-heap extension (absent in old checkpoints).
	if err := enc.Encode(s.k.m); err != nil {
		return nil, err
	}
	if err := enc.Encode(s.k.counters); err != nil {
		return nil, err
	}
	if err := enc.Encode(s.k.order); err != nil {
		return nil, err
	}
	if err := enc.Encode(s.k.pos); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

// GobDecode restores a stream from a checkpoint.  All decoded state is built
// into fresh values and then assigned, so decoding a checkpoint into a Stream
// that is already in use (e.g. an in-place rollback) fully replaces its old
// maps and slices instead of merging stale entries.  Both the historical
// four-value layout and the extended layout written by GobEncode are
// accepted.
func (s *Stream) GobDecode(b []byte) error {
	dec := gob.NewDecoder(bytes.NewReader(b))

	var n int
	var legacyM map[string]int
	var legacyElts []Element
	var alphas []int

	if err := dec.Decode(&n); err != nil {
		return err
	}
	if err := dec.Decode(&legacyM); err != nil {
		return err
	}
	if err := dec.Decode(&legacyElts); err != nil {
		return err
	}
	if err := dec.Decode(&alphas); err != nil {
		return err
	}

	var slotM map[string]int
	var counters []Element
	var order []int
	var pos []int
	err := dec.Decode(&slotM)
	if err == nil {
		if err := dec.Decode(&counters); err != nil {
			return err
		}
		if err := dec.Decode(&order); err != nil {
			return err
		}
		if err := dec.Decode(&pos); err != nil {
			return err
		}

		s.n = n
		s.alphas = alphas
		s.k.m = slotM
		s.k.counters = counters
		s.k.order = order
		s.k.pos = pos
		return nil
	}
	if !errors.Is(err, io.EOF) {
		return err
	}

	// Historical checkpoint: legacyElts is already heap-ordered and legacyM
	// maps keys to heap positions.  Adopt it as the slot layout with an
	// identity heap permutation.
	s.n = n
	s.alphas = alphas
	s.k.m = legacyM
	s.k.counters = legacyElts
	s.k.order = make([]int, len(legacyElts))
	s.k.pos = make([]int, len(legacyElts))
	for i := range legacyElts {
		s.k.order[i] = i
		s.k.pos[i] = i
	}
	return nil
}
