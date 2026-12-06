package pressure

import (
	"math"
	"testing"
)

func TestValidateCurveAccepts(t *testing.T) {
	cases := []Curve{
		{{0, 0}, {1, 1}},
		{{0, 0}, {0.5, 0.2}, {1, 1}},
		{{0, 0}, {0.2, 0.2}, {0.5, 0.2}, {1, 1}}, // flat output is allowed (non-decreasing)
	}
	for i, c := range cases {
		if err := ValidateCurve(c); err != nil {
			t.Fatalf("case %d: expected valid curve, got %v", i, err)
		}
	}
}

func TestValidateCurveRejects(t *testing.T) {
	bad := map[string]Curve{
		"too short":        {{0, 0}},
		"bad start":        {{0.1, 0}, {1, 1}},
		"bad end":          {{0, 0}, {1, 0.9}},
		"out of range":     {{0, 0}, {0.5, 1.2}, {1, 1}},
		"input not strict": {{0, 0}, {0.5, 0.1}, {0.5, 0.6}, {1, 1}},
		"output decrease":  {{0, 0}, {0.4, 0.8}, {0.6, 0.5}, {1, 1}},
	}
	for name, c := range bad {
		if err := ValidateCurve(c); err == nil {
			t.Fatalf("case %q: expected rejection", name)
		}
	}
}

func TestMapLinearInterpolation(t *testing.T) {
	// Mirrors materials/cases.json "normal": input 0.5 -> mapped 0.2.
	c := Curve{{0, 0}, {0.5, 0.2}, {1, 1}}
	got, err := c.Map(0.5)
	if err != nil {
		t.Fatal(err)
	}
	if math.Abs(got-0.2) > 1e-12 {
		t.Fatalf("Map(0.5) = %v, want 0.2", got)
	}
	mid, err := c.Map(0.75) // halfway of the 0.5->1 segment in input
	if err != nil {
		t.Fatal(err)
	}
	want := 0.2 + 0.5*(1-0.2) // 0.6
	if math.Abs(mid-want) > 1e-12 {
		t.Fatalf("Map(0.75) = %v, want %v", mid, want)
	}
	if v, _ := c.Map(-1); v != 0 {
		t.Fatalf("clamp low = %v, want 0", v)
	}
	if v, _ := c.Map(2); v != 1 {
		t.Fatalf("clamp high = %v, want 1", v)
	}
}

func TestContactHysteresis(t *testing.T) {
	m, err := NewContactMachine(0.2, 0.1)
	if err != nil {
		t.Fatal(err)
	}
	if m.Pressed() {
		t.Fatal("initial contact state must be false")
	}
	// Mirrors materials/cases.json "counterexample":
	// 0.21, 0.15, 0.11 stay contacted (dead band), 0.09 releases.
	want := []bool{true, true, true, false}
	for i, raw := range []float64{0.21, 0.15, 0.11, 0.09} {
		if got := m.Update(raw); got != want[i] {
			t.Fatalf("sample %d raw=%v: got %v want %v", i, raw, got, want[i])
		}
	}
}

func TestContactThresholdValidation(t *testing.T) {
	for _, pair := range [][2]float64{{0.1, 0.1}, {0.1, 0.2}, {-0.1, 0.05}, {0.8, 1.1}} {
		if _, err := NewContactMachine(pair[0], pair[1]); err == nil {
			t.Fatalf("pair %v should be rejected (press must be > release, both in [0,1])", pair)
		}
	}
}
