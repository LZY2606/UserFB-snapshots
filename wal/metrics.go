// Copyright 2015 The etcd Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package wal

import (
	"math"
	"sync/atomic"
)

// counter is a lock-free float accumulator standing in for the prometheus
// collectors used upstream.
type counter struct{ bits atomic.Uint64 }

func (c *counter) Add(v float64) {
	for {
		old := c.bits.Load()
		nv := math.Float64bits(math.Float64frombits(old) + v)
		if c.bits.CompareAndSwap(old, nv) {
			return
		}
	}
}

func (c *counter) Value() float64 { return math.Float64frombits(c.bits.Load()) }

type histogram struct {
	count counter
	sum   counter
}

func (h *histogram) Observe(v float64) {
	h.count.Add(1)
	h.sum.Add(v)
}

var (
	walFsyncSec   = &histogram{}
	walWriteSec   = &histogram{}
	walWriteBytes = &counter{}
)

func recType(t int64) *int64 { return &t }

func u64p(v uint64) *uint64 { return &v }
