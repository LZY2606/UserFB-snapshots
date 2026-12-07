package engine

// Scoring sanity checks for the array ownership rules that are easy to miss:
// arrays must not cross into a cell owned by a *blocked* source's desired
// rectangle, growth/shrink/move combinations must not leak, and undo must
// not resurrect ownership from an older generation.

import "testing"

func TestAdjacentArraysInteractOnlyOnOverlap(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "C1", "=SEQ(2,2,10)")
	// A1 owns A1:B2, C1 owns C1:D2, no overlap.
	for addr, text := range map[string]string{
		"A1": "1", "B1": "2", "A2": "3", "B2": "4",
		"C1": "10", "D1": "11", "C2": "12", "D2": "13",
	} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
	// Growing A1 to 2x3 now touches C1's source cell -> blocked, but C1's
	// array remains live and untouched.
	mustEdit(t, s, "A1", "=SEQ(2,3,1)")
	if got := mustText(t, b, "A1"); got != "阻挡C1" {
		t.Fatalf("A1 = %q, want 阻挡C1", got)
	}
	if got := mustText(t, b, "C1"); got != "10" {
		t.Fatalf("C1 = %q, want 10", got)
	}
	if got := mustText(t, b, "D2"); got != "13" {
		t.Fatalf("D2 = %q, want 13", got)
	}
	// B1/A2 are released; nothing was published for A1.
	for _, addr := range []string{"B1", "A2", "B2"} {
		if kind := b.Display(mustCoord(t, addr)).Kind; kind != "empty" {
			t.Fatalf("%s = %q, want empty", addr, kind)
		}
	}
}

func TestBlockedSourceThenBlockerRemovedChain(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "C1", "=SEQ(2,2,10)")
	// D2 is a manual value inside C1's rectangle; C1 first becomes blocked.
	mustEdit(t, s, "C1", "")
	mustEdit(t, s, "D2", "9")
	mustEdit(t, s, "C1", "=SEQ(2,2,10)")
	if got := mustText(t, b, "C1"); got != "阻挡D2" {
		t.Fatalf("C1 = %q, want 阻挡D2", got)
	}
	// A1 is still live.
	if got := mustText(t, b, "A1"); got != "1" {
		t.Fatalf("A1 = %q, want 1", got)
	}
	// Remove the blocker: C1 recovers fully.
	mustEdit(t, s, "D2", "")
	if got := mustText(t, b, "D2"); got != "13" {
		t.Fatalf("D2 = %q, want 13 after recovery", got)
	}
	if got := mustText(t, b, "C1"); got != "10" {
		t.Fatalf("C1 = %q, want 10", got)
	}
	if err := b.VerifyOwnership(); err != nil {
		t.Fatalf("ownership: %v", err)
	}
}

func TestUndoDoesNotResurrectOldOwnership(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "A1", "=SEQ(1,1,7)") // shrink
	mustEdit(t, s, "B2", "9")           // released cell now manual
	mustEdit(t, s, "A1", "=SEQ(2,2,1)") // now blocked by B2
	if got := mustText(t, b, "A1"); got != "阻挡B2" {
		t.Fatalf("A1 = %q, want 阻挡B2", got)
	}
	// Undo the re-add: the manual B2 stays and A1 is back to the shrunk
	// formula that was in effect when B2 was written.
	s.Undo()
	if got := mustText(t, b, "A1"); got != "7" {
		t.Fatalf("A1 = %q, want 7", got)
	}
	if got := mustText(t, b, "B2"); got != "9" {
		t.Fatalf("B2 = %q, want 9", got)
	}
	// Undo the manual B2: A1 still shrunk, B2 released/empty.
	s.Undo()
	if got := mustText(t, b, "B2"); got != "" {
		t.Fatalf("B2 = %q, want empty", got)
	}
	if got := mustText(t, b, "A1"); got != "7" {
		t.Fatalf("A1 = %q, want 7", got)
	}
	if err := b.VerifyOwnership(); err != nil {
		t.Fatalf("ownership after undo: %v", err)
	}
}
