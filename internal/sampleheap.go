// Copyright 2019, LightStep Inc.

package internal

type Vsample[T any] struct {
	Sample T
	Weight float64
}

// SampleHeap is a min-heap of samples ordered by weight.
type SampleHeap[T any] []Vsample[T]

// Push adds v to the heap.
func (sh *SampleHeap[T]) Push(v Vsample[T]) {
	h := append(*sh, v)
	*sh = h

	// Sift up.
	for i := len(h) - 1; i > 0; {
		parent := (i - 1) / 2
		if h[parent].Weight <= h[i].Weight {
			break
		}
		h[parent], h[i] = h[i], h[parent]
		i = parent
	}
}

// Pop removes and returns the minimum-weight sample.
func (sh *SampleHeap[T]) Pop() Vsample[T] {
	h := *sh
	n := len(h) - 1

	top := h[0]
	h[0] = h[n]
	*sh = h[:n]

	// Sift down.
	for i := 0; ; {
		child := 2*i + 1
		if child >= n {
			break
		}
		if right := child + 1; right < n && h[right].Weight < h[child].Weight {
			child = right
		}
		if h[child].Weight >= h[i].Weight {
			break
		}
		h[child], h[i] = h[i], h[child]
		i = child
	}
	return top
}
