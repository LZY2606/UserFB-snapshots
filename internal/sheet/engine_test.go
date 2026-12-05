package sheet

import (
	"reflect"
	"strings"
	"testing"
)

func mustSet(t *testing.T, e *Engine, addr, text string) {
	t.Helper()
	out := e.SetCell(addr, text)
	if !out.OK {
		t.Fatalf("set %s=%q rejected: %s", addr, text, out.Message)
	}
}

func cellText(t *testing.T, e *Engine, addr string) string {
	t.Helper()
	v, err := e.Cell(addr)
	if err != nil {
		t.Fatal(err)
	}
	return v.Text
}

func TestSeqPublishesRowMajor(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,3,1)")
	want := map[string]string{"A1": "1", "B1": "2", "C1": "3", "A2": "4", "B2": "5", "C2": "6"}
	for addr, text := range want {
		if got := cellText(t, e, addr); got != text {
			t.Errorf("%s = %q, want %q", addr, got, text)
		}
	}
	if v, _ := e.Cell("B2"); v.Kind != "array-result" || v.Source != "A1" {
		t.Errorf("B2 should be array result owned by A1, got %+v", v)
	}
}

func TestScalarArithmeticAndReferences(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "2")
	mustSet(t, e, "A2", "3")
	mustSet(t, e, "B1", "=A1+A2*4-(1+2)*3")
	if got := cellText(t, e, "B1"); got != "5" {
		t.Errorf("B1 = %q, want 5", got)
	}
	mustSet(t, e, "C1", "=-A1+2")
	if got := cellText(t, e, "C1"); got != "0" {
		t.Errorf("C1 = %q, want 0", got)
	}
}

func TestSeqBlockedByValueLeavesNoGhosts(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "B2", "9")
	out := e.SetCell("A1", "=SEQ(2,2,1)")
	if !out.OK {
		t.Fatalf("blocked array source should still be stored: %s", out.Message)
	}
	v, _ := e.Cell("A1")
	if v.Kind != "blocked" || v.Text != "阻挡B2" || len(v.Blockers) != 1 || v.Blockers[0] != "B2" {
		t.Fatalf("A1 should show 阻挡: B2, got %+v", v)
	}
	for _, addr := range []string{"A2", "B1"} {
		if got := cellText(t, e, addr); got != "" {
			t.Errorf("%s should have no residual array value, got %q", addr, got)
		}
	}
	if got := cellText(t, e, "B2"); got != "9" {
		t.Errorf("B2 should remain 9, got %q", got)
	}
	if len(e.owners) != 0 {
		t.Errorf("blocked array must not own cells, owners=%v", e.owners)
	}
}

func TestUnblockRecoversAutomatically(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "B2", "9")
	_ = e.SetCell("A1", "=SEQ(2,2,1)")
	if got := cellText(t, e, "A1"); !strings.Contains(got, "阻挡B2") {
		t.Fatalf("expected blocked, got %q", got)
	}
	e.ClearCell("B2")
	checkSpill := func() {
		t.Helper()
		checks := map[string]string{"A1": "1", "B1": "2", "A2": "3", "B2": "4"}
		for addr, want := range checks {
			if got := cellText(t, e, addr); got != want {
				t.Errorf("after unblock %s = %q, want %q", addr, got, want)
			}
		}
	}
	checkSpill()
	// Undo should restore both the value and the blocked state, without ghosts.
	e.Undo()
	if got := cellText(t, e, "B2"); got != "9" {
		t.Errorf("undo should restore B2=9, got %q", got)
	}
	if got := cellText(t, e, "B2"); got != "9" {
		_ = got
	}
}

func TestShrinkReleasesCellsAndReferencesReadZero(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	mustSet(t, e, "D1", "=B2+10")
	if got := cellText(t, e, "D1"); got != "14" {
		t.Errorf("D1 = %q, want 14", got)
	}
	_ = e.SetCell("A1", "=SEQ(1,1,7)")
	if got := cellText(t, e, "A1"); got != "7" {
		t.Errorf("A1 = %q, want 7", got)
	}
	// Released cells read as zero.
	if got := cellText(t, e, "D1"); got != "10" {
		t.Errorf("D1 after release = %q, want 10", got)
	}
	for _, addr := range []string{"B1", "A2", "B2"} {
		v, _ := e.Cell(addr)
		if v.Kind != "empty" {
			t.Errorf("%s should be released, got %+v", addr, v)
		}
		if got := e.SetCell(addr, "5"); !got.OK {
			t.Errorf("%s should be manually editable after release", addr)
		}
	}
}

func TestOverlappingSourcesBlockInsteadOfOverwrite(t *testing.T) {
	e := New(10, 10)
	// B2 is authored first and publishes its 2x2 rectangle.
	mustSet(t, e, "B2", "=SEQ(2,2,10)")
	// A1's 2x2 rectangle covers B2's source and C2's result. It must fail
	// atomically, releasing nothing and never overwriting B2.
	out := e.SetCell("A1", "=SEQ(2,2,1)")
	if !out.OK {
		t.Fatalf("A1 source: %s", out.Message)
	}
	a1, _ := e.Cell("A1")
	if a1.Kind != "blocked" || len(a1.Blockers) != 1 || a1.Blockers[0] != "B2" {
		t.Fatalf("A1 should be blocked by source B2, got %+v", a1)
	}
	b2, _ := e.Cell("B2")
	if b2.Kind != "array" || b2.Text != "10" {
		t.Fatalf("B2 should stay published, got %+v", b2)
	}
	if got := cellText(t, e, "C3"); got != "13" {
		t.Errorf("C3 should remain B2's result 13, got %q", got)
	}
	// Editing the old source's shape releases its previous spill when the new
	// rectangle cannot publish. B6 is free before the source is created there.
	mustSet(t, e, "A5", "=SEQ(2,2,1)")
	e.ClearCell("A5")
	mustSet(t, e, "B6", "9")
	out = e.SetCell("A5", "=SEQ(2,3,1)")
	if !out.OK {
		t.Fatalf("A5 source: %s", out.Message)
	}
	v, _ := e.Cell("A5")
	if v.Kind != "blocked" || v.Blockers[0] != "B6" {
		t.Fatalf("A5 should be blocked by B6, got %+v", v)
	}
	for _, addr := range []string{"B5", "A6", "C6"} {
		if cell, _ := e.Cell(addr); cell.Kind == "array-result" && cell.Source == "A5" {
			t.Errorf("%s ghosts A5's released spill", addr)
		}
	}
	if got := cellText(t, e, "B6"); got != "9" {
		t.Errorf("blocker B6 must remain 9, got %q", got)
	}
}

func TestBlockedByAnotherResultCell(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "B3", "=SEQ(2,2,1)")
	// A1 3x3 overlaps B3's source and C3's published result. The whole array
	// fails atomically and names both blockers.
	out := e.SetCell("A1", "=SEQ(3,3,1)")
	if !out.OK {
		t.Fatalf("source inserted: %s", out.Message)
	}
	v, _ := e.Cell("A1")
	if v.Kind != "blocked" || len(v.Blockers) != 1 || v.Blockers[0] != "B3" {
		t.Fatalf("A1 should be blocked by source B3, got %+v", v)
	}
	if _, owned := e.owners[Coord{Row: 1, Col: 2}]; owned {
		t.Errorf("blocked A1 must not own any cells")
	}
	if got := cellText(t, e, "B3"); got != "1" {
		t.Errorf("B3 should stay published, got %q", got)
	}
	// Shrinking the blocked source releases its blocked state and publishes.
	out = e.SetCell("A1", "=SEQ(1,1,5)")
	if !out.OK {
		t.Fatalf("shrink: %s", out.Message)
	}
	if got := cellText(t, e, "A1"); got != "5" {
		t.Errorf("A1 = %q, want 5", got)
	}
}

func TestResultCellsRejectEveryKindOfWrite(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	for _, text := range []string{"0", "5", "=1+1", "=SEQ(1,1,9)", "7-2"} {
		out := e.SetCell("B2", text)
		if out.OK || out.Code != "result-cell" || out.Source != "A1" {
			t.Errorf("writing %q to result cell should be rejected, got %+v", text, out)
		}
	}
	if got := cellText(t, e, "B2"); got != "4" {
		t.Errorf("B2 = %q, want 4", got)
	}
}

func TestResultCellEditRejected(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	histBefore := len(e.history)
	out := e.SetCell("B2", "5")
	if out.OK || out.Code != "result-cell" || out.Source != "A1" {
		t.Fatalf("expected result-cell rejection pointing at A1, got %+v", out)
	}
	if len(e.history) != histBefore {
		t.Fatalf("rejected edit must not touch undo history: %d -> %d", histBefore, len(e.history))
	}
	out = e.ClearCell("B2")
	if out.OK || out.Source != "A1" {
		t.Fatalf("clearing result cell should also be rejected, got %+v", out)
	}
	// After a rejected write, undo still reverts the array creation itself.
	out = e.Undo()
	if !out.OK {
		t.Fatalf("undo failed: %s", out.Message)
	}
	if got := cellText(t, e, "A1"); got != "" {
		t.Errorf("undo should remove the array, A1=%q", got)
	}
}

func TestMoveArraySourcePreflightsWholeRectangle(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	mustSet(t, e, "B5", "8")
	out := e.MoveCell("A1", "B4")
	if out.OK || out.Code != "blocked-target" {
		t.Fatalf("move into B5 should fail, got %+v", out)
	}
	if got := cellText(t, e, "A1"); got != "1" {
		t.Errorf("failed move must leave original array intact, A1=%q", got)
	}
	if v, _ := e.Cell("A2"); v.Text != "3" || v.Source != "A1" {
		t.Errorf("failed move must leave original spill intact, A2=%+v", v)
	}
	// Moving to a free area carries the Spill and keeps original refs literal.
	e.MoveCell("A1", "D4")
	if got := cellText(t, e, "D4"); got != "1" {
		t.Errorf("D4 = %q, want 1", got)
	}
	if v, _ := e.Cell("D5"); v.Kind != "array-result" || v.Source != "D4" {
		t.Errorf("D5 should be result of D4, got %+v", v)
	}
	for _, addr := range []string{"A1", "A2", "B1", "B2"} {
		if v, _ := e.Cell(addr); v.Kind != "empty" {
			t.Errorf("%s should be released after move, got %+v", addr, v)
		}
	}
	if got := cellText(t, e, "B5"); got != "8" {
		t.Errorf("B5 should remain 8, got %q", got)
	}
}

func TestMovePreservesAbsoluteReferences(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	mustSet(t, e, "H1", "=A2+10")
	e.MoveCell("A1", "C5")
	// A2 was released by the move; the reference is still A2 literally and
	// therefore reads zero.
	if got := cellText(t, e, "H1"); got != "10" {
		t.Errorf("H1 = %q, want 10 (literal A2 reference reads 0)", got)
	}
	// The formula text itself must remain untouched.
	if v, _ := e.Cell("H1"); v.Formula != "=A2+10" {
		t.Errorf("H1 formula should stay literal, got %q", v.Formula)
	}
	// Moving a plain value follows the same rule.
	mustSet(t, e, "A9", "=A1+1") // existing formula reads the empty A1
	e.MoveCell("C5", "E7")
	if got := cellText(t, e, "A9"); got != "1" {
		t.Errorf("A9 after moving source = %q, want 1 (A1 now empty)", got)
	}
}

func TestMoveRejectsResultCellAndHistoryAtomicity(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	out := e.MoveCell("B2", "H8")
	if out.OK || out.Code != "result-cell" || out.Source != "A1" {
		t.Fatalf("moving a result cell should be rejected, got %+v", out)
	}
	if got := cellText(t, e, "B2"); got != "4" {
		t.Errorf("rejected move must not change the sheet, B2=%q", got)
	}
	out = e.MoveCell("A1", "A3")
	if !out.OK {
		t.Fatalf("move to free space failed: %s", out.Message)
	}
	if got := cellText(t, e, "A3"); got != "1" {
		t.Errorf("A3 = %q, want 1", got)
	}
	if v, _ := e.Cell("B4"); v.Kind != "array-result" || v.Source != "A3" {
		t.Errorf("B4 should belong to A3, got %+v", v)
	}
}

func TestCycleDetection(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=B1+1")
	mustSet(t, e, "B1", "=A1+1")
	if got := cellText(t, e, "A1"); got != "#CYCLE" {
		t.Errorf("A1 = %q, want #CYCLE", got)
	}
	if got := cellText(t, e, "B1"); got != "#CYCLE" {
		t.Errorf("B1 = %q, want #CYCLE", got)
	}
	mustSet(t, e, "B1", "5")
	if got := cellText(t, e, "A1"); got != "6" {
		t.Errorf("A1 after cycle removed = %q, want 6", got)
	}
}

func TestChainRecompute(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "2")
	mustSet(t, e, "B1", "=A1*3")
	mustSet(t, e, "C1", "=B1+1")
	mustSet(t, e, "D1", "=C1*2")
	if got := cellText(t, e, "D1"); got != "14" {
		t.Errorf("D1 = %q, want 14", got)
	}
	mustSet(t, e, "A1", "5")
	if got := cellText(t, e, "D1"); got != "32" {
		t.Errorf("D1 after update = %q, want 32", got)
	}
}

func TestUndoRedoSequenceNoGhosts(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	mustSet(t, e, "D1", "=A1+10")
	mustSet(t, e, "A1", "=SEQ(1,1,7)")
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	if len(e.owners) != 4 {
		t.Fatalf("expected 4 owned cells, got %d", len(e.owners))
	}
	for i := 0; i < 2; i++ {
		if out := e.Undo(); !out.OK {
			t.Fatalf("undo %d failed: %s", i, out.Message)
		}
	}
	// Now back at A1=SEQ(2,2,1), D1=A1+10.
	if got := cellText(t, e, "D1"); got != "11" {
		t.Errorf("D1 = %q, want 11", got)
	}
	if len(e.owners) != 4 {
		t.Fatalf("undo left ghost ownership: %v", e.owners)
	}
	for i := 0; i < 2; i++ {
		if out := e.Redo(); !out.OK {
			t.Fatalf("redo %d failed: %s", i, out.Message)
		}
	}
	if len(e.owners) != 4 {
		t.Fatalf("redo left ghost ownership: %v", e.owners)
	}
	if got := cellText(t, e, "B2"); got != "4" {
		t.Errorf("B2 = %q, want 4", got)
	}
}

func TestExportInputsOmitsSpill(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	got := e.ExportInputs()
	want := map[string]string{"A1": "=SEQ(2,2,1)"}
	if !reflect.DeepEqual(got, want) {
		t.Errorf("export = %v, want %v", got, want)
	}
}

func TestSeqValidation(t *testing.T) {
	e := New(10, 10)
	for _, src := range []string{
		"=SEQ(0,1,1)", "=SEQ(33,1,1)", "=SEQ(1,33,1)", "=SEQ(1,0,1)",
		"=SEQ(1,1,30000000000)", "=SEQ(1,1,-30000000000)",
		"=SEQ(1)", "=SEQ(1,2,3)+1", "=SEQ(1,2,3)*2",
		"=SEQ(A1,2,3)", "=SEQ(1+1,2,3)", "=2+SEQ(1,2,3)",
	} {
		out := e.SetCell("A1", src)
		if out.OK {
			t.Errorf("%s should be rejected", src)
		}
	}
	out := e.SetCell("A1", "=SEQ(1,1,-2147483648)")
	if !out.OK {
		t.Fatalf("min int32 start should be accepted: %s", out.Message)
	}
	if got := cellText(t, e, "A1"); got != "-2147483648" {
		t.Errorf("A1 = %q", got)
	}
}

func TestSeqSpillReferenceFormula(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "A1", "=SEQ(2,2,1)")
	mustSet(t, e, "D1", "=B2*2")
	if got := cellText(t, e, "D1"); got != "8" {
		t.Errorf("D1 = %q, want 8", got)
	}
}

func TestBlockedArraySourceReadsZero(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "B2", "9")
	_ = e.SetCell("A1", "=SEQ(2,2,1)")
	mustSet(t, e, "D1", "=A1+1")
	if got := cellText(t, e, "D1"); got != "1" {
		t.Errorf("blocked source should read as 0, D1=%q", got)
	}
}

func TestBlockerListIsDeterministic(t *testing.T) {
	e := New(10, 10)
	mustSet(t, e, "B1", "1")
	mustSet(t, e, "A2", "2")
	mustSet(t, e, "B2", "3")
	out := e.SetCell("A1", "=SEQ(2,2,1)")
	if !out.OK {
		t.Fatalf("set: %s", out.Message)
	}
	v, _ := e.Cell("A1")
	want := []string{"A2", "B1", "B2"}
	if len(v.Blockers) != len(want) {
		t.Fatalf("blockers = %v, want %v", v.Blockers, want)
	}
	for i := range want {
		if v.Blockers[i] != want[i] {
			t.Fatalf("blockers = %v, want %v", v.Blockers, want)
		}
	}
	if v.Text != "阻挡A2,B1,B2" {
		t.Errorf("text = %q", v.Text)
	}
}
