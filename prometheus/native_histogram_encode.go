// Copyright 2026 The Prometheus Authors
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

package prometheus

import (
	"slices"
	"sync"
	"sync/atomic"
	"unsafe"

	dto "github.com/prometheus/client_model/go"
)

// sparseEntry is one populated sparse bucket while building the export
// layout. The count is the bucket's absolute population.
type sparseEntry struct {
	key   int
	count int64
}

// sparseSpan is the layout of one dto.BucketSpan before its pointer fields
// are filled in.
type sparseSpan struct {
	offset int32
	length uint32
}

// sparseScratch holds reusable slices for encoding one sign side of a
// native histogram. It is owned by a histogramCounts and only touched while
// the histogram's write mutex is held (Write and the bucket-management
// paths are serialized), so reusing the backing arrays across scrapes is
// safe and keeps the hot scrape path allocation-free after warm-up.
type sparseScratch struct {
	entries []sparseEntry
	spans   []sparseSpan
}

// sparseLayout is the sorted, span-grouped encoding of one sign side.
// The slices alias the reusable scratch of the source histogramCounts and
// are only valid until that scratch is used again.
type sparseLayout struct {
	entries    []sparseEntry
	spans      []sparseSpan
	deltaCount int
}

// buildSparseLayout ranges over a sparse bucket map once, collects the
// populated keys with their counts, sorts them, and computes the span
// grouping and the number of delta slots exactly like the former makeBuckets.
func buildSparseLayout(m *sync.Map, scratch *sparseScratch) sparseLayout {
	entries := scratch.entries[:0]
	m.Range(func(k, v any) bool {
		entries = append(entries, sparseEntry{
			key:   k.(int),
			count: atomic.LoadInt64(v.(*int64)),
		})
		return true
	})
	slices.SortFunc(entries, func(a, b sparseEntry) int {
		switch {
		case a.key < b.key:
			return -1
		case a.key > b.key:
			return 1
		default:
			return 0
		}
	})

	spans := scratch.spans[:0]
	deltaCount := 0
	nextI := 0
	for n, e := range entries {
		i := e.key
		iDelta := int32(i - nextI)
		if n == 0 || iDelta > 2 {
			// A new span starts here. Its offset is the distance from the
			// next key encoded by the previous span (0 for the first span).
			// The offset may be negative for buckets with negative keys
			// (observations with absolute value below 1).
			spans = append(spans, sparseSpan{offset: iDelta})
		} else {
			// Small gap: encode empty buckets for the missing keys. Each
			// empty position contributes a zero delta slot.
			spans[len(spans)-1].length += uint32(iDelta)
			deltaCount += int(iDelta)
		}
		// The populated bucket itself contributes one encoded position.
		spans[len(spans)-1].length++
		deltaCount++
		nextI = i + 1
	}

	scratch.entries = entries
	scratch.spans = spans
	return sparseLayout{entries: entries, spans: spans, deltaCount: deltaCount}
}

// nativeWriteArena is a bump allocator backed by a single byte slice. All
// scalar pointer targets and delta arrays of one native-histogram Write are
// carved from it, so assembling the dto.Histogram needs only one bulk
// allocation instead of one allocation per scalar field, span offset, span
// length, and delta slice. The arena is not retained by the histogram; the
// dto.Histogram graph references the carved memory and therefore keeps the
// whole backing array alive until the export has been marshaled.
type nativeWriteArena struct {
	buf []byte
	pos int
}

func newNativeWriteArena(size int) *nativeWriteArena {
	return &nativeWriteArena{buf: make([]byte, size)}
}

// bumpSize advances the cursor by n bytes with the given alignment. It is
// used both for sizing the arena and for allocating from it, so the two
// must stay in sync.
func bumpSize(pos, n, align int) int {
	return (pos+align-1)&^(align-1) + n
}

func (a *nativeWriteArena) alloc(n, align int) unsafe.Pointer {
	start := (a.pos + align - 1) &^ (align - 1)
	end := start + n
	if end > len(a.buf) {
		panic("nativeWriteArena: arena too small for native histogram export")
	}
	a.pos = end
	return unsafe.Pointer(&a.buf[start])
}

func (a *nativeWriteArena) uint64Ptr() *uint64 {
	return (*uint64)(a.alloc(int(unsafe.Sizeof(uint64(0))), int(unsafe.Alignof(uint64(0)))))
}

func (a *nativeWriteArena) float64Ptr() *float64 {
	return (*float64)(a.alloc(int(unsafe.Sizeof(float64(0))), int(unsafe.Alignof(float64(0)))))
}

func (a *nativeWriteArena) int32Ptr() *int32 {
	return (*int32)(a.alloc(int(unsafe.Sizeof(int32(0))), int(unsafe.Alignof(int32(0)))))
}

func (a *nativeWriteArena) uint32Ptr() *uint32 {
	return (*uint32)(a.alloc(int(unsafe.Sizeof(uint32(0))), int(unsafe.Alignof(uint32(0)))))
}

func (a *nativeWriteArena) int64Slice(n int) []int64 {
	size := n * int(unsafe.Sizeof(int64(0)))
	p := a.alloc(size, int(unsafe.Alignof(int64(0))))
	return unsafe.Slice((*int64)(p), n)
}

// nativeWriteArenaSize computes the exact arena size for the allocation
// order used by Write and fillSparseSide.
func nativeWriteArenaSize(pos, neg sparseLayout) int {
	p := 0
	// Scalar pointer targets assigned in Write, in allocation order.
	p = bumpSize(p, int(unsafe.Sizeof(int32(0))), int(unsafe.Alignof(int32(0))))     // Schema
	p = bumpSize(p, int(unsafe.Sizeof(float64(0))), int(unsafe.Alignof(float64(0)))) // ZeroThreshold
	p = bumpSize(p, int(unsafe.Sizeof(uint64(0))), int(unsafe.Alignof(uint64(0))))   // ZeroCount
	p = bumpSize(p, int(unsafe.Sizeof(uint64(0))), int(unsafe.Alignof(uint64(0))))   // SampleCount
	p = bumpSize(p, int(unsafe.Sizeof(float64(0))), int(unsafe.Alignof(float64(0)))) // SampleSum
	for _, l := range []sparseLayout{pos, neg} {
		if len(l.entries) == 0 {
			continue
		}
		p = bumpSize(p, l.deltaCount*int(unsafe.Sizeof(int64(0))), int(unsafe.Alignof(int64(0)))) // deltas
		for range l.spans {
			p = bumpSize(p, int(unsafe.Sizeof(int32(0))), int(unsafe.Alignof(int32(0))))   // Offset
			p = bumpSize(p, int(unsafe.Sizeof(uint32(0))), int(unsafe.Alignof(uint32(0)))) // Length
		}
	}
	return p
}

// fillSparseSide writes the delta stream into arena-backed storage and
// builds the dto.BucketSpan slice with arena-backed Offset/Length pointers.
// The encoding is identical to the former makeBuckets: gaps of one or two
// keys are filled with zero buckets rather than starting a new span.
func fillSparseSide(arena *nativeWriteArena, l sparseLayout) ([]*dto.BucketSpan, []int64) {
	if len(l.entries) == 0 {
		return nil, nil
	}

	deltas := arena.int64Slice(l.deltaCount)
	spanPtrs := make([]*dto.BucketSpan, len(l.spans))
	spanObjs := make([]dto.BucketSpan, len(l.spans))

	// Emit the delta stream, mirroring makeBuckets' cumulative-previous
	// count logic (the "count" of an inserted gap position is zero).
	d := 0
	var prevCount int64
	nextI := 0
	for n, e := range l.entries {
		i := e.key
		iDelta := int32(i - nextI)
		if n == 0 || iDelta > 2 {
			// New span; no gap positions to insert.
		} else {
			for range iDelta {
				deltas[d] = -prevCount
				d++
				prevCount = 0
			}
		}
		deltas[d] = e.count - prevCount
		d++
		prevCount = e.count
		nextI = i + 1
	}

	for s, sp := range l.spans {
		offset := arena.int32Ptr()
		*offset = sp.offset
		length := arena.uint32Ptr()
		*length = sp.length
		spanObjs[s].Offset = offset
		spanObjs[s].Length = length
		spanPtrs[s] = &spanObjs[s]
	}
	return spanPtrs, deltas
}
