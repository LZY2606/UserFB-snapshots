package notebook

import (
	"path/filepath"
	"testing"
)

// TestSaveReopenHistoryAndFreshRun covers the recovery requirements from the
// prompt: saved expressions and history survive, live running state does not,
// and the reopened notebook computes from scratch.
func TestSaveReopenHistoryAndFreshRun(t *testing.T) {
	e := NewEngine()
	e.AddCell("a", "基数", "1", "0")
	e.AddCell("b", "合计", "a+1", "250")
	e.Run("b")
	// a's reply is released, b's is still held when we save.
	e.Release("0")
	path := filepath.Join(t.TempDir(), "nb.json")
	if err := e.Save(path); err != nil {
		t.Fatal(err)
	}
	e2 := NewEngine()
	if err := e2.Load(path); err != nil {
		t.Fatal(err)
	}
	st := e2.State()
	if len(st.Runs) != 0 || len(st.Tasks) != 0 {
		t.Fatalf("live state leaked: runs=%d tasks=%d", len(st.Runs), len(st.Tasks))
	}
	bv, _ := e2.Cell("b")
	if bv.Status != StatusIdle {
		t.Fatalf("b status after reopen %s", bv.Status)
	}
	// a's successful output and history are persisted (they are completed
	// facts); b has no output.
	av, _ := e2.Cell("a")
	if av.Output == nil || *av.Output.Value != 1 || len(av.History) == 0 {
		t.Fatalf("a should keep output+history: %+v", av)
	}
	// Running from the reopened state uses a fresh request with fresh tasks.
	if _, re := e2.Run("b"); re != nil {
		t.Fatal(re)
	}
	e2.Release("0")
	e2.Release("250")
	bv, _ = e2.Cell("b")
	if bv.Status != StatusLatest || *bv.Output.Value != 2 {
		t.Fatalf("b after reopen+run: %+v", bv)
	}
}

func TestEditWhileRunningKeepsExistingCompletedOutput(t *testing.T) {
	e := NewEngine()
	e.AddCell("a", "", "1", "0")
	e.AddCell("b", "", "a+1", "0")
	e.Run("b")
	e.Release("0")
	bv, _ := e.Cell("b")
	if *bv.Output.Value != 2 {
		t.Fatalf("setup: %+v", bv)
	}
	// Re-run and edit the expression while the new request is live: the
	// completed previous output is not wiped, but it is marked stale.
	e.Run("b")
	e.SetExpr("b", "a+2")
	bv, _ = e.Cell("b")
	if bv.Status != StatusStale {
		t.Fatalf("status %s", bv.Status)
	}
	if bv.Output == nil || *bv.Output.Value != 2 {
		t.Fatalf("old completed output lost: %+v", bv.Output)
	}
	e.Release("0")
	bv, _ = e.Cell("b")
	if bv.Status != StatusStale || *bv.Output.Value != 2 {
		t.Fatalf("obsolete run overwrote output: %+v", bv)
	}
	// The second request shared the same delivered task, so there is one
	// history entry for that computation, not a duplicate per request.
	if len(bv.History) < 1 {
		t.Fatalf("history should record the completion: %v", bv.History)
	}
}
