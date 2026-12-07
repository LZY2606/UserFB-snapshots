package engine

import "testing"

func TestCheckPlacementOnEmptyBook(t *testing.T) {
	b := NewBook()
	if blocker, reason, ok := b.CheckPlacement(Coord{Row: 1, Col: 1}, SeqSpec{Rows: 2, Cols: 2, Start: 1}); !ok {
		t.Fatalf("empty book should accept placement: %v %v %v", blocker, reason, ok)
	}
	if _, _, ok := b.CheckPlacement(Coord{Row: 39, Col: 1}, SeqSpec{Rows: 3, Cols: 1, Start: 1}); ok {
		t.Fatalf("out-of-bounds placement should fail")
	}
	if _, _, ok := b.CheckPlacement(Coord{Row: 1, Col: 31}, SeqSpec{Rows: 1, Cols: 3, Start: 1}); ok {
		t.Fatalf("rectangle past last column should fail")
	}
}

func TestPlacementFreeIgnoresTheMovingSource(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	if blocker, _, ok := b.PlacementFree(mustCoord(t, "A1"), mustCoord(t, "A2"), SeqSpec{Rows: 2, Cols: 2, Start: 1}); !ok {
		t.Fatalf("moving onto own released cells should be free, blocked by %s", blocker)
	}
	mustEdit(t, s, "A1", "=SEQ(1,1,1)")
	if _, reason, ok := b.PlacementFree(mustCoord(t, "A1"), mustCoord(t, "C3"), SeqSpec{Rows: 1, Cols: 1, Start: 1}); !ok {
		t.Fatalf("empty target should be free: %s", reason)
	}
	mustEdit(t, s, "C3", "5")
	// A manual value at the destination blocks the whole move.
	if _, reason, ok := b.PlacementFree(mustCoord(t, "A1"), mustCoord(t, "C3"), SeqSpec{Rows: 1, Cols: 1, Start: 1}); ok {
		t.Fatalf("manual target must block, got free (reason %q)", reason)
	}
}
