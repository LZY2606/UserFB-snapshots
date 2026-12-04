package notebook

import (
	"testing"
)

func newTest(t *testing.T, cells map[string]string) *Engine {
	t.Helper()
	e := NewEngine()
	for id, ex := range cells {
		if _, err := e.AddCell(id, "", ex, "0"); err != nil {
			t.Fatal(err)
		}
	}
	return e
}

func TestOverflowAndPrecedence(t *testing.T) {
	e := newTest(t, map[string]string{
		"a": "1+2*3",
		"b": "2147483647+1",
		"c": "-2147483648-2",
	})
	if _, re := e.Run("a"); re != nil {
		t.Fatal(re)
	}
	rel, err := e.Release("0")
	if err != nil {
		t.Fatal(err)
	}
	if len(rel.Released) == 0 {
		t.Fatal("nothing released")
	}
	cv, _ := e.Cell("a")
	if cv.Status != StatusLatest || cv.Output == nil || *cv.Output.Value != 7 {
		t.Fatalf("a = %+v", cv)
	}
	if _, re := e.Run("b"); re != nil {
		t.Fatal(re)
	}
	e.Release("0")
	bv, _ := e.Cell("b")
	if bv.Status != StatusFailed || bv.Output.Error == "" {
		t.Fatalf("b should fail: %+v", bv)
	}
}

func TestCycleBeforeExecution(t *testing.T) {
	e := newTest(t, map[string]string{"a": "b+1", "b": "a+1"})
	_, re := e.Run("a")
	if re == nil || re.Kind != "cycle" {
		t.Fatalf("expected cycle, got %+v", re)
	}
	if len(e.tasks) != 0 {
		t.Fatalf("cycle created tasks: %d", len(e.tasks))
	}
}

func TestStaleAfterUpstreamEdit(t *testing.T) {
	e := newTest(t, map[string]string{"a": "1", "b": "a+1"})
	if _, re := e.Run("b"); re != nil {
		t.Fatal(re)
	}
	if err := e.SetExpr("a", "5"); err != nil {
		t.Fatal(err)
	}
	e.Release("0")
	av, _ := e.Cell("a")
	bv, _ := e.Cell("b")
	if av.Status != StatusStale {
		t.Fatalf("a status %s", av.Status)
	}
	if bv.Status != StatusStale {
		t.Fatalf("b status %s", bv.Status)
	}
	if av.Output != nil {
		t.Fatalf("superseded output must not become current: %+v", av.Output)
	}
}

func TestSharedCancel(t *testing.T) {
	e := NewEngine()
	for id, ex := range map[string]string{"a": "1", "b": "a+1", "c": "a+2"} {
		if _, err := e.AddCell(id, "", ex, "0"); err != nil {
			t.Fatal(err)
		}
	}
	e.Run("b")
	e.Run("c")
	keyA := ""
	for _, tv := range e.State().Tasks {
		if tv.CellID == "a" {
			keyA = tv.Key
			if len(tv.UserRuns) != 2 {
				t.Fatalf("a users %v", tv.UserRuns)
			}
		}
	}
	if keyA == "" {
		t.Fatal("no shared task")
	}
	res, err := e.Cancel("b")
	if err != nil {
		t.Fatal(err)
	}
	if !res.Cancelled {
		t.Fatal("cancel failed")
	}
	for _, tv := range e.State().Tasks {
		if tv.Key == keyA && tv.State == "cancelled" {
			t.Fatal("shared a stopped after only one cancel")
		}
	}
	e.Cancel("c")
	for _, tv := range e.State().Tasks {
		if tv.Key == keyA && tv.State != "cancelled" {
			t.Fatalf("a state %s after last user cancelled", tv.State)
		}
	}
}

func TestSaveLoadDropsRunning(t *testing.T) {
	e := newTest(t, map[string]string{"a": "1", "b": "a+1"})
	e.Run("b")
	path := t.TempDir() + "/nb.json"
	if err := e.Save(path); err != nil {
		t.Fatal(err)
	}
	e2 := NewEngine()
	if err := e2.Load(path); err != nil {
		t.Fatal(err)
	}
	st := e2.State()
	if len(st.Runs) != 0 || len(st.Tasks) != 0 {
		t.Fatalf("live state restored: %+v", st)
	}
	bv, _ := e2.Cell("b")
	if bv.Status == StatusRunning {
		t.Fatal("running state restored")
	}
}

func TestMinIntLiteral(t *testing.T) {
	e := newTest(t, map[string]string{"a": "-2147483648", "b": "2147483648", "c": "-2147483648-1", "d": "-(-2147483648)"})
	e.Run("a")
	e.Release("0")
	av, _ := e.Cell("a")
	if av.Status != StatusLatest || *av.Output.Value != -2147483648 {
		t.Fatalf("a: %+v", av)
	}
	e.Run("b")
	e.Release("0")
	bv, _ := e.Cell("b")
	if bv.Status != StatusFailed {
		t.Fatalf("positive 2147483648 must fail: %+v", bv)
	}
	e.Run("c")
	e.Release("0")
	cv, _ := e.Cell("c")
	if cv.Status != StatusFailed {
		t.Fatalf("min-1 must overflow: %+v", cv)
	}
	e.Run("d")
	e.Release("0")
	dv, _ := e.Cell("d")
	if dv.Status != StatusFailed {
		t.Fatalf("negating min must overflow: %+v", dv)
	}
}

func TestSelfReferenceIsCycle(t *testing.T) {
	e := newTest(t, map[string]string{"a": "1"})
	if err := e.SetExpr("a", "a+1"); err != nil {
		t.Fatal(err)
	}
	_, re := e.Run("a")
	if re == nil || re.Kind != "cycle" || re.Cycle[0] != "a" {
		t.Fatalf("self cycle: %+v", re)
	}
}

func TestRemovedIDCannotBeReused(t *testing.T) {
	e := newTest(t, map[string]string{"a": "1", "b": "a+1"})
	if err := e.RemoveCell("a"); err != nil {
		t.Fatal(err)
	}
	if _, err := e.AddCell("a", "", "2", "0"); err == nil {
		t.Fatal("reusing removed id should fail")
	}
}

func TestLateSuccessNeverOverwritesOrPropagates(t *testing.T) {
	e := NewEngine()
	for id, ex := range map[string]string{"a": "1", "b": "a+1", "c": "b+1"} {
		if _, err := e.AddCell(id, "", ex, "0"); err != nil {
			t.Fatal(err)
		}
	}
	// c depends on b depends on a. Run c, then edit a while in flight.
	if _, re := e.Run("c"); re != nil {
		t.Fatal(re)
	}
	if err := e.SetExpr("a", "5"); err != nil {
		t.Fatal(err)
	}
	// The old run is obsolete: releasing every bucket must not produce a
	// current output for b or c, and must not start a new run for them.
	e.Release("0")
	e.Release("250")
	e.Release("800")
	for _, id := range []string{"a", "b", "c"} {
		cv, _ := e.Cell(id)
		if cv.Output != nil {
			t.Fatalf("cell %s got a current output from the obsolete run: %+v", id, cv.Output)
		}
	}
	// Exactly one run exists and it is marked obsolete.
	if len(e.runs) != 1 || !e.runs["r1"].Obsolete {
		t.Fatalf("expected one obsolete run, got %+v", e.runs)
	}
	// Each old task still recorded a historical result.
	if len(e.cells["b"].History) == 0 {
		t.Fatal("old b success missing from history")
	}
	// A fresh run produces the new values.
	e.Run("c")
	e.Release("0")
	cv, _ := e.Cell("c")
	if cv.Status != StatusLatest || cv.Output == nil || *cv.Output.Value != 7 {
		t.Fatalf("fresh c: %+v", cv)
	}
}

func TestMoveByNamePreservesMeaning(t *testing.T) {
	e := NewEngine()
	e.AddCell("x", "first", "5", "0")
	e.AddCell("y", "second", "x*2", "0")
	e.Run("y")
	e.Release("0")
	yv, _ := e.Cell("y")
	if yv.Output == nil || *yv.Output.Value != 10 {
		t.Fatalf("before move: %+v", yv)
	}
	if err := e.Move("y", 0); err != nil {
		t.Fatal(err)
	}
	yv, _ = e.Cell("y")
	if yv.Output == nil || *yv.Output.Value != 10 || yv.Status != StatusLatest {
		t.Fatalf("move changed meaning: %+v", yv)
	}
}

func TestCancelTargetWithManyDependencies(t *testing.T) {
	e := NewEngine()
	e.AddCell("p", "v1", "1", "0")
	e.AddCell("q", "v2", "p+1", "0")
	e.AddCell("r", "v3", "q*2", "0")
	_, re := e.Run("r")
	if re != nil {
		t.Fatal(re)
	}
	res, _ := e.Cancel("r")
	if !res.Cancelled {
		t.Fatal("cancel should succeed")
	}
	// All three tasks belonged only to r, so all stop.
	for _, id := range []string{"p", "q", "r"} {
		if tv := taskForCell(e, id); tv != nil && tv.State != "cancelled" {
			t.Fatalf("%s still %s", id, tv.State)
		}
	}
}

func taskForCell(e *Engine, id string) *TaskView {
	st := e.State()
	for i := range st.Tasks {
		if st.Tasks[i].CellID == id {
			return &st.Tasks[i]
		}
	}
	return nil
}

func TestReleaseIsIdempotent(t *testing.T) {
	e := NewEngine()
	e.AddCell("a", "n", "2", "0")
	e.AddCell("b", "m", "a+1", "0")
	e.Run("b")
	r1, _ := e.Release("0")
	if len(r1.Released) != 2 {
		t.Fatalf("released %v", r1.Released)
	}
	r2, _ := e.Release("0")
	if len(r2.Released) != 0 {
		t.Fatalf("second release should be empty, got %v", r2.Released)
	}
	bv, _ := e.Cell("b")
	if bv.Output == nil || *bv.Output.Value != 3 {
		t.Fatalf("b: %+v", bv)
	}
}

func TestAutoIDAfterLoad(t *testing.T) {
	e := NewEngine()
	e.AddCell("", "n1", "1", "0") // c1
	e.AddCell("", "n2", "2", "0") // c2
	path := t.TempDir() + "/nb.json"
	if err := e.Save(path); err != nil {
		t.Fatal(err)
	}
	e2 := NewEngine()
	if err := e2.Load(path); err != nil {
		t.Fatal(err)
	}
	c, err := e2.AddCell("", "n3", "3", "0")
	if err != nil {
		t.Fatal(err)
	}
	if c.ID != "c3" {
		t.Fatalf("new id after load = %s, want c3 (collision?)", c.ID)
	}
}

func TestMoveAllPositions(t *testing.T) {
	e := NewEngine()
	for _, id := range []string{"a", "b", "c", "d"} {
		e.AddCell(id, "", "1", "0")
	}
	// Move d to the top.
	e.Move("d", 0)
	if got := e.State().Order; len(got) != 4 || got[0] != "d" || got[1] != "a" || got[2] != "b" || got[3] != "c" {
		t.Fatalf("d→0: %v", got)
	}
	// Move d to index 2 (final position 2).
	e.Move("d", 2)
	if got := e.State().Order; got[0] != "a" || got[1] != "b" || got[2] != "d" || got[3] != "c" {
		t.Fatalf("d→2: %v", got)
	}
	// Move a to the bottom.
	e.Move("a", 3)
	if got := e.State().Order; got[0] != "b" || got[1] != "d" || got[2] != "c" || got[3] != "a" {
		t.Fatalf("a→3: %v", got)
	}
}
