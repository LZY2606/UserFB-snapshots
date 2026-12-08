package metrics

import "testing"

func TestMeterRateMeanSemantics(t *testing.T) {
	m := NewMeter()
	m.Mark(10)
	first := m.RateMean()
	if first <= 0 {
		t.Fatalf("RateMean did not reflect the mark immediately: %v", first)
	}
	if second := m.RateMean(); second != first {
		t.Fatalf("RateMean changed without new marks: %v != %v", second, first)
	}
	snap := m.Snapshot()
	if snap.RateMean() != m.RateMean() {
		t.Fatalf("snapshot RateMean %v != live %v", snap.RateMean(), m.RateMean())
	}
	before := m.RateMean()
	m.Mark(1_000_000)
	if after := m.RateMean(); after <= before {
		t.Fatalf("RateMean did not move after a new mark: before=%v after=%v", before, after)
	}
	// EWMA rates stay untouched between arbiter ticks.
	r1, r5, r15 := m.Rate1(), m.Rate5(), m.Rate15()
	if m.Rate1() != r1 || m.Rate5() != r5 || m.Rate15() != r15 {
		t.Fatal("EWMA rates changed without a tick")
	}
}
