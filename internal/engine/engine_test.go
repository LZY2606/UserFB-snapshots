package engine

import (
	"testing"
)

func mustEdit(t *testing.T, s *Session, addr, raw string) EditResult {
	t.Helper()
	return s.Edit(mustCoord(t, addr), raw)
}

func mustCoord(t *testing.T, addr string) Coord {
	t.Helper()
	c, err := ParseCoord(addr)
	if err != nil {
		t.Fatalf("bad coordinate %s: %v", addr, err)
	}
	return c
}

func mustText(t *testing.T, b *Book, addr string) string {
	t.Helper()
	return b.DisplayText(mustCoord(t, addr))
}

func TestSeqRowMajorAndScalar(t *testing.T) {
	s := NewSession()
	b := s.Book()
	if r := mustEdit(t, s, "A1", "=SEQ(2,3,1)"); !r.OK {
		t.Fatalf("apply SEQ failed: %s", r.Message)
	}
	// Row-major: 1..3 on row 1, 4..6 on row 2.
	want := map[string]string{
		"A1": "1", "B1": "2", "C1": "3",
		"A2": "4", "B2": "5", "C2": "6",
	}
	for addr, text := range want {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
	// References to overflow results and arithmetic precedence.
	if r := mustEdit(t, s, "E1", "=A2+B2*C2"); !r.OK {
		t.Fatalf("apply scalar failed: %s", r.Message)
	}
	if got := mustText(t, b, "E1"); got != "34" {
		t.Fatalf("E1 = %q, want 34", got)
	}
	if r := mustEdit(t, s, "E2", "=(A1+B1)*3"); !r.OK {
		t.Fatalf("apply scalar failed: %s", r.Message)
	}
	if got := mustText(t, b, "E2"); got != "9" {
		t.Fatalf("E2 = %q, want 9", got)
	}
	// A negative SEQ start and the smallest int32 start.
	if r := mustEdit(t, s, "A8", "=SEQ(1,3,-2147483648)"); !r.OK {
		t.Fatalf("negative start failed: %s", r.Message)
	}
	for addr, text := range map[string]string{"A8": "-2147483648", "B8": "-2147483647", "C8": "-2147483646"} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
}

func TestBlockedArrayShowsBlockerAndReleasesOldArea(t *testing.T) {
	// A blocker inside the rectangle makes the whole array fail: the source
	// shows 阻挡<地址>, previously published result cells are released, and
	// the blocker itself is never overwritten.
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	// Place the hand-written value while the source is temporarily absent;
	// editing over a live result is rejected by the editor.
	mustEdit(t, s, "A1", "")
	mustEdit(t, s, "B2", "9")
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	if got := mustText(t, b, "A1"); got != "阻挡B2" {
		t.Fatalf("A1 = %q, want 阻挡B2", got)
	}
	if got := mustText(t, b, "B2"); got != "9" {
		t.Fatalf("B2 = %q, want 9", got)
	}
	// B1 and A2 must have been released (empty, not stale array values).
	for _, addr := range []string{"B1", "A2"} {
		if got := b.Display(mustCoord(t, addr)).Kind; got != "empty" {
			t.Fatalf("%s kind = %q, want empty", addr, got)
		}
	}
	// Released cells read as 0 from formulas.
	mustEdit(t, s, "D1", "=B1+A2")
	if got := mustText(t, b, "D1"); got != "0" {
		t.Fatalf("D1 = %q, want 0 (released cells count as empty)", got)
	}
}

func TestDeleteBlockerRecovers(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(3,2,10)")
	mustEdit(t, s, "A1", "")
	mustEdit(t, s, "B3", "7")
	mustEdit(t, s, "A1", "=SEQ(3,2,10)")
	if got := mustText(t, b, "A1"); got != "阻挡B3" {
		t.Fatalf("A1 = %q, want 阻挡B3", got)
	}
	mustEdit(t, s, "B3", "")
	if a, ok := b.ArrayAt(mustCoord(t, "A1")); !ok || !a.Live {
		t.Fatalf("array did not recover after deleting blocker: %+v", a)
	}
	// 10..15 row-major: A1=10,B1=11,A2=12,B2=13,A3=14,B3=15
	want := map[string]string{"A1": "10", "B1": "11", "A2": "12", "B2": "13", "A3": "14", "B3": "15"}
	for addr, text := range want {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
}

func TestResizeReleasesExtraCells(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(3,3,1)")
	mustEdit(t, s, "E1", "=C3")
	if got := mustText(t, b, "E1"); got != "9" {
		t.Fatalf("E1 = %q, want 9", got)
	}
	mustEdit(t, s, "A1", "=SEQ(1,1,7)")
	if got := mustText(t, b, "A1"); got != "7" {
		t.Fatalf("A1 = %q, want 7", got)
	}
	for _, addr := range []string{"B1", "C1", "A2", "B2", "C2", "A3", "B3", "C3"} {
		if kind := b.Display(mustCoord(t, addr)).Kind; kind != "empty" {
			t.Fatalf("%s kind = %q, want empty after shrinking", addr, kind)
		}
	}
	// The reference now reads the released cell as 0.
	if got := mustText(t, b, "E1"); got != "0" {
		t.Fatalf("E1 = %q, want 0 after release", got)
	}
	// Released cells can be edited manually.
	if r := mustEdit(t, s, "C3", "5"); !r.OK {
		t.Fatalf("released cell not editable: %s", r.Message)
	}
	if got := mustText(t, b, "C3"); got != "5" {
		t.Fatalf("C3 = %q, want 5", got)
	}
}

func TestResultCellEditRejectedAndPointsAtSource(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	beforeLen := s.History().Len()
	r := s.Edit(mustCoord(t, "B2"), "5")
	if r.OK {
		t.Fatalf("editing a result cell must be rejected")
	}
	if want := "B2 是数组结果格，不能直接编辑；请选中源格 A1 修改"; r.Message != want {
		t.Fatalf("message = %q, want %q", r.Message, want)
	}
	if s.History().Len() != beforeLen {
		t.Fatalf("rejected edit added a history entry")
	}
	if src, ok := b.SourceOf(mustCoord(t, "B2")); !ok || src != (Coord{Row: 1, Col: 1}) {
		t.Fatalf("SourceOf(B2) = %v, %v; want A1", src, ok)
	}
	// Clearing a result cell is also refused: it belongs to its source.
	if r := s.Edit(mustCoord(t, "B2"), ""); r.OK {
		t.Fatalf("clearing a result cell must be rejected")
	}
	// The sheet itself is unchanged.
	if got := mustText(t, b, "B2"); got != "4" {
		t.Fatalf("B2 = %q, want 4", got)
	}
}

func TestMoveSourceChecksWholeTargetAndKeepsOriginOnFailure(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "D2", "9")
	// D2 is a hand-written value; moving to C1 would need C1..D2, blocked.
	r := s.Move(mustCoord(t, "A1"), mustCoord(t, "C1"))
	if r.OK {
		t.Fatalf("move into occupied rectangle must fail")
	}
	// Original array intact.
	for addr, text := range map[string]string{"A1": "1", "B1": "2", "A2": "3", "B2": "4"} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("origin %s = %q, want %q", addr, got, text)
		}
	}
	if s.History().Len() != 2 {
		t.Fatalf("failed move pushed history: %d", s.History().Len())
	}
	// Successful move into a free area.
	r = s.Move(mustCoord(t, "A1"), mustCoord(t, "A4"))
	if !r.OK {
		t.Fatalf("move to free area failed: %s", r.Message)
	}
	for addr, text := range map[string]string{"A4": "1", "B4": "2", "A5": "3", "B5": "4"} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
	for _, addr := range []string{"A1", "B1", "A2", "B2"} {
		if kind := b.Display(mustCoord(t, addr)).Kind; kind != "empty" {
			t.Fatalf("old result %s occupied after move: %s", addr, kind)
		}
	}
}

func TestMoveSourceOntoItsOwnReleasedCells(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	// B2 is currently a result of the same array; moving the source to B2
	// overlaps its own rectangle, which is allowed because the old area is
	// released first and re-claimed around the new anchor.
	r := s.Move(mustCoord(t, "A1"), mustCoord(t, "B2"))
	if !r.OK {
		t.Fatalf("moving onto own released cells failed: %s", r.Message)
	}
	for addr, text := range map[string]string{"B2": "1", "C2": "2", "B3": "3", "C3": "4"} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
	if kind := b.Display(mustCoord(t, "A1")).Kind; kind != "empty" {
		t.Fatalf("A1 = %q, want empty", kind)
	}
}

func TestMoveKeepsReferencesAbsolute(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "D1", "=B2")
	if got := mustText(t, b, "D1"); got != "4" {
		t.Fatalf("D1 = %q, want 4", got)
	}
	if r := s.Move(mustCoord(t, "A1"), mustCoord(t, "A8")); !r.OK {
		t.Fatalf("move failed: %s", r.Message)
	}
	// The reference text is unchanged (absolute coordinate) and the old
	// location now reads empty 0.
	if raw := b.Text(mustCoord(t, "D1")); raw != "=B2" {
		t.Fatalf("D1 formula text = %q, want =B2", raw)
	}
	if got := mustText(t, b, "D1"); got != "0" {
		t.Fatalf("D1 = %q, want 0 after moving the referenced array", got)
	}
}

func TestUndoRestoresLayoutAndOwnership(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "A1", "")
	mustEdit(t, s, "B2", "9")
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	if got := mustText(t, b, "A1"); got != "阻挡B2" {
		t.Fatalf("A1 = %q, want blocked", got)
	}
	r := s.Undo()
	if !r.OK {
		t.Fatalf("undo failed: %s", r.Message)
	}
	// Undo removed the array formula; B2 stays hand-written.
	if got := mustText(t, b, "A1"); got != "" {
		t.Fatalf("A1 after undo = %q, want empty", got)
	}
	if got := mustText(t, b, "B2"); got != "9" {
		t.Fatalf("B2 after undo = %q, want 9", got)
	}
	r = s.Undo()
	if !r.OK {
		t.Fatalf("undo failed: %s", r.Message)
	}
	// The hand-written value is undone too; A1 is empty at that point in
	// history because the source was cleared before it was blocked.
	if got := mustText(t, b, "A1"); got != "" {
		t.Fatalf("A1 after second undo = %q, want empty", got)
	}
	if got := mustText(t, b, "B2"); got != "" {
		t.Fatalf("B2 after second undo = %q, want empty", got)
	}
	if err := b.VerifyOwnership(); err != nil {
		t.Fatalf("ownership after undo: %v", err)
	}
}

func TestEditIntoResultIsRefusedBeforeMutating(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	before := b.Display(mustCoord(t, "B2")).Text
	if r := mustEdit(t, s, "B2", "9"); r.OK {
		t.Fatalf("edit over a result cell must be rejected, got %+v", r)
	}
	if got := mustText(t, b, "B2"); got != before {
		t.Fatalf("B2 changed to %q", got)
	}
	if s.History().Len() != 1 {
		t.Fatalf("history length = %d, want 1", s.History().Len())
	}
}

func TestRepeatedActionsLeaveNoGhostOwnership(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	mustEdit(t, s, "A1", "")            // free the area
	mustEdit(t, s, "B2", "9")           // manual
	mustEdit(t, s, "A1", "=SEQ(2,2,1)") // blocked
	mustEdit(t, s, "B2", "")            // recovers
	s.Move(mustCoord(t, "A1"), mustCoord(t, "D4"))
	// Shrink and regrow at the new anchor.
	mustEdit(t, s, "D4", "=SEQ(1,1,5)")
	s.Undo()
	s.Undo()
	s.Redo()
	steps := []struct {
		addr, raw string
	}{
		{"A1", "=SEQ(2,3,1)"},
		{"C3", "8"},
		{"C3", ""},
		{"A1", "=SEQ(1,1,2)"},
		{"D1", "=B3*2"},
	}
	for _, st := range steps {
		if r := mustEdit(t, s, st.addr, st.raw); !r.OK {
			t.Fatalf("step %s=%s rejected: %s", st.addr, st.raw, r.Message)
		}
		if err := b.VerifyOwnership(); err != nil {
			t.Fatalf("after %s=%s: %v", st.addr, st.raw, err)
		}
	}
	// Undo everything.
	for s.History().CanUndo() {
		if r := s.Undo(); !r.OK {
			t.Fatalf("undo failed: %s", r.Message)
		}
		if err := b.VerifyOwnership(); err != nil {
			t.Fatalf("after undo: %v", err)
		}
	}
	// Redo everything.
	for s.History().CanRedo() {
		if r := s.Redo(); !r.OK {
			t.Fatalf("redo failed: %s", r.Message)
		}
		if err := b.VerifyOwnership(); err != nil {
			t.Fatalf("after redo: %v", err)
		}
	}
}

func TestCycleReportsCycleAndPublishesNothingPartial(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=B1")
	mustEdit(t, s, "B1", "=A1")
	if got := mustText(t, b, "A1"); got != "#CYCLE" {
		t.Fatalf("A1 = %q, want #CYCLE", got)
	}
	if got := mustText(t, b, "B1"); got != "#CYCLE" {
		t.Fatalf("B1 = %q, want #CYCLE", got)
	}
	// Break the cycle: both resolve.
	mustEdit(t, s, "A1", "1")
	if got := mustText(t, b, "B1"); got != "1" {
		t.Fatalf("B1 = %q, want 1 after cycle broken", got)
	}
	// A three-cell cycle is detected as a whole as well.
	mustEdit(t, s, "J1", "=J2")
	mustEdit(t, s, "J2", "=J3")
	mustEdit(t, s, "J3", "=J1")
	for _, addr := range []string{"J1", "J2", "J3"} {
		if got := mustText(t, b, addr); got != "#CYCLE" {
			t.Fatalf("%s = %q, want #CYCLE", addr, got)
		}
	}
}

func TestOverlapOfTwoArraysBlocksSecondWholeRectangle(t *testing.T) {
	s := NewSession()
	b := s.Book()
	mustEdit(t, s, "A1", "=SEQ(2,2,1)")
	// A source placed on another array's published result is rejected by the
	// editor; the rectangle is never partially taken.
	if r := mustEdit(t, s, "B2", "=SEQ(2,2,10)"); r.OK {
		t.Fatalf("placing an array source on another array's result must be rejected")
	}
	// Placing an array whose rectangle reaches another array's source cell is
	// accepted, but blocked: the source shows the blocking address and none
	// of its cells are published.
	mustEdit(t, s, "E1", "=SEQ(2,2,10)")
	if r := mustEdit(t, s, "D1", "=SEQ(2,2,20)"); !r.OK {
		t.Fatalf("overlapping source should be accepted-but-blocked: %s", r.Message)
	}
	if got := mustText(t, b, "D1"); got != "阻挡E1" {
		t.Fatalf("D1 = %q, want 阻挡E1", got)
	}
	if a, ok := b.ArrayAt(mustCoord(t, "E1")); !ok || !a.Live {
		t.Fatalf("E1 array = %+v, want live", a)
	}
	// Only D2 belongs solely to the blocked array; it stays empty.
	if kind := b.Display(mustCoord(t, "D2")).Kind; kind != "empty" {
		t.Fatalf("D2 kind = %q, want empty", kind)
	}
	// The first array stays live and owns its rectangle.
	for addr, text := range map[string]string{"A1": "1", "B1": "2", "A2": "3", "B2": "4"} {
		if got := mustText(t, b, addr); got != text {
			t.Fatalf("%s = %q, want %q", addr, got, text)
		}
	}
}

func TestOutOfBoundsArrayIsBlockedNotPartial(t *testing.T) {
	s := NewSession()
	b := s.Book()
	// 2x2 at B39 fits exactly; 3x3 at B39 would exceed the sheet, so the new
	// source is accepted but blocked (it publishes nothing).
	if r := mustEdit(t, s, "B39", "=SEQ(2,2,1)"); !r.OK {
		t.Fatalf("in-bounds array failed: %s", r.Message)
	}
	if r := mustEdit(t, s, "B39", "=SEQ(3,3,1)"); !r.OK {
		t.Fatalf("out-of-bounds source should be accepted-but-blocked: %s", r.Message)
	}
	if got := mustText(t, b, "B39"); got != "阻挡B39" {
		t.Fatalf("B39 = %q, want 阻挡B39", got)
	}
	// The previous 2x2 claim was released; no partial cells remain.
	for _, addr := range []string{"B40", "C39", "C40"} {
		if kind := b.Display(mustCoord(t, addr)).Kind; kind != "empty" {
			t.Fatalf("%s kind = %q, want empty", addr, kind)
		}
	}
}

func TestParserRules(t *testing.T) {
	good := []string{
		"SEQ(2,2,1)", "SEQ(1,32,-2147483648)", "SEQ(1,1,+5)",
		"1+2*3", "(1+2)*3", "-A1", "-(-A1)", "a1+B2", "SEQ ( 2 , 2 , 1 )",
	}
	for _, src := range good {
		if _, err := ParseFormula(src); err != nil {
			t.Fatalf("ParseFormula(%q) error: %v", src, err)
		}
	}
	bad := []string{
		"SEQ(0,1,1)", "SEQ(1,33,1)", "SEQ(1,1,2147483648)", "SEQ(1,1,-2147483649)",
		"SEQ(2)", "SEQ(1,1)", "SEQ(1,1,1,1)", "SEQ(A1,1,1)",
		"1+SEQ(1,1,1)", "SEQ(1,1,1)+1", "(SEQ(1,1,1))", "seq(1,1,1)",
		"2.5", "A1+A99", "A0", "foo", "1+", "*2", "()", "1**2",
	}
	for _, src := range bad {
		if _, err := ParseFormula(src); err == nil {
			t.Fatalf("ParseFormula(%q) should fail", src)
		}
	}
}

func TestInputClassification(t *testing.T) {
	cases := []struct {
		raw  string
		want InputKind
	}{
		{"", InputEmpty}, {"  ", InputEmpty},
		{"12", InputLiteral}, {"-7", InputLiteral}, {"+3", InputLiteral},
		{"=SEQ(2,2,1)", InputFormula}, {"=1+2", InputFormula},
		{"abc", InputInvalid}, {"1.5", InputInvalid}, {"12x", InputInvalid},
	}
	for _, c := range cases {
		if got := ClassifyInput(c.raw); got != c.want {
			t.Fatalf("ClassifyInput(%q) = %v, want %v", c.raw, got, c.want)
		}
	}
}
