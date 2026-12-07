package workbook

import (
	"testing"

	"fingrid/internal/engine"
)

func mustAddr(t *testing.T, addr string) engine.Coord {
	t.Helper()
	c, err := engine.ParseCoord(addr)
	if err != nil {
		t.Fatalf("bad addr %s: %v", addr, err)
	}
	return c
}

// A workbook file may store a hand-written value inside a later array's
// rectangle (the file does not come from our editor). Opening it must yield
// the defined blocked state, not an error: the source shows 阻挡<地址>, the
// stored value survives, and cells not covered by the blocker are released.
func TestStoredValueInsideRectangleBlocks(t *testing.T) {
	sess := engine.NewSession()
	b := sess.Book()
	// Simulate file load: source first, stored value second.
	if r := sess.Seed(mustAddr(t, "B2"), "=SEQ(2,2,1)"); !r.OK {
		t.Fatalf("seed source: %s", r.Message)
	}
	if r := sess.Seed(mustAddr(t, "C3"), "9"); !r.OK {
		t.Fatalf("seed value: %s", r.Message)
	}
	if got := b.DisplayText(mustAddr(t, "B2")); got != "阻挡C3" {
		t.Fatalf("B2 = %q, want 阻挡C3", got)
	}
	if got := b.DisplayText(mustAddr(t, "C3")); got != "9" {
		t.Fatalf("C3 = %q, want 9", got)
	}
	// C2 and B3 were released, not partially published.
	for _, addr := range []string{"C2", "B3"} {
		if kind := b.Display(mustAddr(t, addr)).Kind; kind != "empty" {
			t.Fatalf("%s kind = %q, want empty", addr, kind)
		}
	}
}
