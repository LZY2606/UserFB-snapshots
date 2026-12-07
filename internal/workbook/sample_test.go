package workbook

import (
	"testing"

	"fingrid/internal/engine"
)

func TestSampleLoadsAndComputes(t *testing.T) {
	s := engine.NewSession()
	if err := LoadSample(s); err != nil {
		t.Fatalf("LoadSample: %v", err)
	}
	b := s.Book()
	want := map[string]string{
		"A1": "100", "B1": "101", "C1": "102",
		"A2": "103", "B2": "104", "C2": "105",
		"D1": "208", // B2*2
		"D2": "95",  // A1 + 0 - 5
		"F1": "7", "G1": "8", "H1": "9",
		"F3": "18",
	}
	for addr, text := range want {
		c, err := engine.ParseCoord(addr)
		if err != nil {
			t.Fatalf("bad sample addr %s: %v", addr, err)
		}
		if got := b.DisplayText(c); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
}

func TestSampleBlockingScenario(t *testing.T) {
	s := engine.NewSession()
	if err := LoadSample(s); err != nil {
		t.Fatalf("LoadSample: %v", err)
	}
	b := s.Book()
	// Resizing F1 to 3 rows reaches the hand-written F3 and must block.
	f1, _ := engine.ParseCoord("F1")
	if r := s.Edit(f1, "=SEQ(3,1,1)"); !r.OK {
		t.Fatalf("resize F1 failed: %s", r.Message)
	}
	if got := b.DisplayText(f1); got != "阻挡F3" {
		t.Fatalf("F1 = %q, want 阻挡F3", got)
	}
	f3, _ := engine.ParseCoord("F3")
	if got := b.Text(f3); got != "18" {
		t.Fatalf("F3 = %q, want 18", got)
	}
}
