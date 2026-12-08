// Copyright 2019, LightStep Inc.

package internal

import "container/heap"

type Vsample[T any] struct {
	Sample T
	Weight float64
}

// SampleHeap is a min-heap of samples ordered by weight.
type SampleHeap[T any] []Vsample[T]

// heapOps adapts a *SampleHeap to container/heap.
type heapOps[T any] struct {
	h *SampleHeap[T]
}

func (o heapOps[T]) Len() int           { return len(*o.h) }
func (o heapOps[T]) Less(i, j int) bool { return (*o.h)[i].Weight < (*o.h)[j].Weight }
func (o heapOps[T]) Swap(i, j int)      { (*o.h)[i], (*o.h)[j] = (*o.h)[j], (*o.h)[i] }

func (o heapOps[T]) Push(x any) {
	*o.h = append(*o.h, x.(Vsample[T]))
}

func (o heapOps[T]) Pop() any {
	old := *o.h
	n := len(old) - 1
	x := old[n]
	*o.h = old[:n]
	return x
}

// Push adds v to the heap.
func (sh *SampleHeap[T]) Push(v Vsample[T]) {
	heap.Push(heapOps[T]{sh}, v)
}

// Pop removes and returns the minimum-weight sample.
func (sh *SampleHeap[T]) Pop() Vsample[T] {
	return heap.Pop(heapOps[T]{sh}).(Vsample[T])
}
