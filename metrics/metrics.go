// Package metrics provides the tiny subset of go-ethereum/metrics used by the
// freezer: counting meters and gauges.
package metrics

import "sync/atomic"

// Meter counts marked events.
type Meter struct{ count atomic.Int64 }

// NewInactiveMeter returns a meter.
func NewInactiveMeter() *Meter { return new(Meter) }

// Mark records n events.
func (m *Meter) Mark(n int64) { m.count.Add(n) }

// Count returns the number of recorded events.
func (m *Meter) Count() int64 { return m.count.Load() }

// Gauge holds an int64 value.
type Gauge struct{ v atomic.Int64 }

// NewGauge returns a gauge.
func NewGauge() *Gauge { return new(Gauge) }

func (g *Gauge) Inc(n int64)    { g.v.Add(n) }
func (g *Gauge) Dec(n int64)    { g.v.Add(-n) }
func (g *Gauge) Update(n int64) { g.v.Store(n) }
func (g *Gauge) Value() int64   { return g.v.Load() }
