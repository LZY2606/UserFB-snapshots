package analyze_test

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
	"borrowcheck/internal/replay"
)

func loadMaterial(t *testing.T, rel string) map[string]any {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "materials", rel))
	if err != nil {
		t.Fatalf("read material %s: %v", rel, err)
	}
	var v map[string]any
	if err := json.Unmarshal(b, &v); err != nil {
		t.Fatal(err)
	}
	return v
}

func prepareInput(t *testing.T, v any) *lang.Program {
	t.Helper()
	b, err := json.Marshal(v)
	if err != nil {
		t.Fatal(err)
	}
	var p lang.Program
	if err := json.Unmarshal(b, &p); err != nil {
		t.Fatal(err)
	}
	if err := lang.Prepare(&p); err != nil {
		t.Fatalf("prepare: %v", err)
	}
	return &p
}

func TestNormalCaseAllLegal(t *testing.T) {
	cases := loadMaterial(t, "cases.json")
	list := cases["cases"].([]any)
	var input map[string]any
	for _, c := range list {
		cm := c.(map[string]any)
		if cm["name"] == "normal" {
			input = cm["input"].(map[string]any)
		}
	}
	if input == nil {
		t.Fatal("normal case missing")
	}
	p := prepareInput(t, input)
	rep := analyze.Analyze(p)
	if len(rep.Diagnostics) != 0 {
		t.Fatalf("expected no diagnostics, got %+v", rep.Diagnostics)
	}
	if rep.AssignmentCount != 1 {
		t.Fatalf("expected 1 assignment, got %d", rep.AssignmentCount)
	}
	tr := analyze.Run(p, map[string]bool{})
	if len(tr.Steps) != 7 {
		t.Fatalf("expected 7 steps, got %d", len(tr.Steps))
	}
	for _, s := range tr.Steps {
		if !s.OK {
			t.Errorf("step %d %q unexpected failure: %s", s.Seq, s.Text, s.Message)
		}
	}
	// Find r ended and s active from the snapshot.
	snap := tr.Final.Bindings
	byName := map[string]analyze.BindingSnap{}
	for _, b := range snap {
		byName[b.Name] = b
	}
	if byName["r"].Active {
		t.Error("r should be ended")
	}
	if !byName["s"].Active {
		t.Error("s should remain active after r ended")
	}
	if byName["A"].Resource != byName["r"].Resource || byName["A"].Resource != byName["s"].Resource {
		t.Error("A/r/s should share one resource")
	}
}

func TestCounterexampleFreezeAndRecovery(t *testing.T) {
	cases := loadMaterial(t, "cases.json")
	list := cases["cases"].([]any)
	var input map[string]any
	for _, c := range list {
		cm := c.(map[string]any)
		if cm["name"] == "counterexample" {
			input = cm["input"].(map[string]any)
		}
	}
	p := prepareInput(t, input)
	rep := analyze.Analyze(p)
	if len(rep.Diagnostics) != 1 {
		t.Fatalf("expected exactly 1 diagnostic, got %d: %+v", len(rep.Diagnostics), rep.Diagnostics)
	}
	d := rep.Diagnostics[0]
	if d.Loc != 3 {
		t.Errorf("expected loc 3 (4th instruction write p), got %d", d.Loc)
	}
	if d.Code != analyze.CodeExclusiveFrozen {
		t.Errorf("expected code %s, got %s", analyze.CodeExclusiveFrozen, d.Code)
	}
	if d.Witness.Rank != 0 || len(d.Witness.Assignment) != 0 {
		t.Errorf("expected empty rank-0 witness, got %+v", d.Witness)
	}
	names := []string{}
	for _, cn := range d.Chain {
		names = append(names, cn.Name)
	}
	want := []string{"A", "p", "c"}
	if len(names) != len(want) {
		t.Fatalf("chain %v want %v", names, want)
	}
	for i := range want {
		if names[i] != want[i] {
			t.Fatalf("chain %v want %v", names, want)
		}
	}
	var pNode, cNode *analyze.ChainNode
	for i := range d.Chain {
		switch d.Chain[i].Name {
		case "p":
			pNode = &d.Chain[i]
		case "c":
			cNode = &d.Chain[i]
		}
	}
	if pNode == nil || !pNode.Frozen {
		t.Error("p should be marked frozen in chain")
	}
	if cNode == nil || !cNode.Blocking {
		t.Error("c should be the blocking child")
	}
	tr := analyze.Run(p, d.Witness.Assignment)
	if tr.Steps[3].OK {
		t.Error("step 4 write p must be rejected while frozen")
	}
	if !hasName(tr.Steps[3].State.Frozen, "p") {
		t.Error("p must appear in frozen set at step 4")
	}
	if !tr.Steps[4].OK || !containsStr(tr.Steps[4].Event, "恢复") {
		t.Errorf("step 5 end c should succeed and announce recovery, ok=%v event=%q", tr.Steps[4].OK, tr.Steps[4].Event)
	}
	if !tr.Steps[5].OK {
		t.Errorf("step 6 write p should be legal after recovery: %s", tr.Steps[5].Message)
	}
	if len(tr.Steps[5].State.Frozen) != 0 {
		t.Errorf("frozen set should be empty after recovery, got %v", tr.Steps[5].State.Frozen)
	}
	// Independent replayer agrees.
	raw, _ := json.Marshal(input)
	v, err := replay.Replay(raw, map[string]bool{}, 3)
	if err != nil {
		t.Fatal(err)
	}
	if !v.Reproduces || v.Code != analyze.CodeExclusiveFrozen {
		t.Fatalf("replay should reproduce loc 3: %+v", v)
	}
	v2, err := replay.Replay(raw, map[string]bool{}, 5)
	if err != nil {
		t.Fatal(err)
	}
	if v2.Reproduces {
		t.Fatalf("replay at loc 5 (after end c) must be legal, got %+v", v2)
	}
}

func TestRecoveryCorrelatedBranches(t *testing.T) {
	cases := loadMaterial(t, "cases.json")
	list := cases["cases"].([]any)
	var input map[string]any
	for _, c := range list {
		cm := c.(map[string]any)
		if cm["name"] == "recovery" {
			input = cm["input"].(map[string]any)
		}
	}
	p := prepareInput(t, input)
	rep := analyze.Analyze(p)
	if len(rep.Diagnostics) != 0 {
		for _, d := range rep.Diagnostics {
			t.Errorf("unexpected diagnostic loc=%d %s: %s", d.Loc, d.Code, d.Message)
		}
	}
	if rep.AssignmentCount != 2 {
		t.Fatalf("expected 2 assignments, got %d", rep.AssignmentCount)
	}
	for _, r := range rep.Runs {
		if len(r.IllegalLocs) != 0 {
			t.Errorf("rank %d has illegal locs %v", r.Rank, r.IllegalLocs)
		}
	}
	truePath := analyze.Run(p, map[string]bool{"b": true})
	falsePath := analyze.Run(p, map[string]bool{"b": false})
	var rTrue, aTrue, bTrue analyze.BindingSnap
	for _, b := range truePath.Final.Bindings {
		switch b.Name {
		case "r":
			rTrue = b
		case "A":
			aTrue = b
		case "B":
			bTrue = b
		}
	}
	if rTrue.Resource != aTrue.Resource {
		t.Errorf("b=true: r must alias A's resource (%s vs %s)", rTrue.Resource, aTrue.Resource)
	}
	if rTrue.Resource == bTrue.Resource {
		t.Error("b=true: r must NOT alias B's resource")
	}
	var rFalse, aFalse, bFalse analyze.BindingSnap
	for _, b := range falsePath.Final.Bindings {
		switch b.Name {
		case "r":
			rFalse = b
		case "A":
			aFalse = b
		case "B":
			bFalse = b
		}
	}
	if rFalse.Resource != bFalse.Resource || rFalse.Resource == aFalse.Resource {
		t.Errorf("b=false: r must alias B's resource (r=%s A=%s B=%s)", rFalse.Resource, aFalse.Resource, bFalse.Resource)
	}
	// The second if's writes are legal on their correlated paths.
	var writeB, writeA *analyze.Step
	for i := range truePath.Steps {
		if truePath.Steps[i].Loc == 4 {
			writeB = &truePath.Steps[i]
		}
	}
	for i := range falsePath.Steps {
		if falsePath.Steps[i].Loc == 5 {
			writeA = &falsePath.Steps[i]
		}
	}
	if writeB == nil || !writeB.OK {
		t.Errorf("b=true step loc4 write B should be ok, got %+v", writeB)
	}
	if writeA == nil || !writeA.OK {
		t.Errorf("b=false step loc5 write A should be ok, got %+v", writeA)
	}
}

func TestBorrowProgramMinimalWitnessOrder(t *testing.T) {
	sample := loadMaterial(t, "borrow-program.json")
	p := prepareInput(t, sample)
	rep := analyze.Analyze(p)
	if len(rep.Diagnostics) != 1 {
		t.Fatalf("expected 1 diagnostic, got %d", len(rep.Diagnostics))
	}
	d := rep.Diagnostics[0]
	if d.Loc != 5 {
		t.Errorf("expected loc 5 (first write r), got %d", d.Loc)
	}
	if d.Witness.Assignment["b"] != false || d.Witness.Rank != 0 {
		t.Errorf("lex-min witness must be b=false rank0, got %+v", d.Witness)
	}
	if len(d.Chain) == 0 || d.Chain[0].Name != "B" {
		t.Errorf("b=false path chain root must be B, got %+v", d.Chain)
	}
	raw, _ := json.Marshal(sample)
	if v, err := replay.Replay(raw, map[string]bool{"b": false}, 5); err != nil || !v.Reproduces {
		t.Fatalf("minimal witness replay failed: %+v err=%v", v, err)
	}
	if v, err := replay.Replay(raw, map[string]bool{"b": true}, 5); err != nil || !v.Reproduces {
		t.Fatalf("b=true also triggers loc5 (all valuations checked): %+v err=%v", v, err)
	}
	if v, err := replay.Replay(raw, map[string]bool{"b": false}, 7); err != nil || v.Reproduces {
		t.Fatalf("loc7 write r after end s must be legal: %+v err=%v", v, err)
	}
}

func TestFlagIDSortingAndLexMinimality(t *testing.T) {
	// Declared out of order; Prepare sorts ids -> [a b]. The violation at
	// loc2 (write A inside `if b`) only happens with a=true (mut A as p) and
	// b=true (the write branch), so the unique witness rank is 3.
	prog := map[string]any{
		"flags": []string{"b", "a"},
		"program": []any{
			"own A",
			map[string]any{"if": "a", "then": []any{"mut A as p"}},
			map[string]any{"if": "b", "then": []any{"write A"}},
		},
	}
	p := prepareInput(t, prog)
	if got := p.Flags[0]; got != "a" || p.Flags[1] != "b" {
		t.Fatalf("flags should be sorted [a b], got %v", p.Flags)
	}
	rep := analyze.Analyze(p)
	if len(rep.Diagnostics) != 1 {
		t.Fatalf("expected 1 diag, got %+v", rep.Diagnostics)
	}
	w := rep.Diagnostics[0].Witness
	if w.Rank != 3 || !w.Assignment["a"] || !w.Assignment["b"] {
		t.Fatalf("expected rank3 {a:true,b:true}, got rank=%d assign=%v", w.Rank, w.Assignment)
	}

	// An unused extra flag makes the all-false valuation the minimal witness
	// for the always-on freeze violation.
	prog2 := map[string]any{
		"flags": []string{"c", "b"},
		"program": []any{
			"own A", "mut A as p", "mut p as c", "write p", "end c", "write p",
		},
	}
	p2 := prepareInput(t, prog2)
	rep2 := analyze.Analyze(p2)
	if len(rep2.Diagnostics) != 1 {
		t.Fatalf("expected 1 diag, got %d", len(rep2.Diagnostics))
	}
	w2 := rep2.Diagnostics[0].Witness
	if w2.Rank != 0 || w2.Assignment["b"] || w2.Assignment["c"] {
		t.Fatalf("expected all-false rank0 witness, got %+v", w2)
	}
}

func TestMoveAndNamespaceRules(t *testing.T) {
	// Blocked move while a borrow exists; after ending the borrow the move
	// succeeds; ending an owner name is rejected.
	prog := map[string]any{
		"program": []any{
			"own A",         // loc0
			"shared A as r", // loc1
			"move A as B",   // loc2: blocked MOVE_WITH_BORROWS
			"end r",         // loc3: legal
			"move A as B",   // loc4: legal
			"read B",        // loc5: legal
			"end B",         // loc6: B is owner -> END_TARGET_IS_OWNER
		},
	}
	rep := analyze.Analyze(prepareInput(t, prog))
	byLoc := map[int]analyze.Diagnostic{}
	for _, d := range rep.Diagnostics {
		byLoc[d.Loc] = d
	}
	if d, ok := byLoc[2]; !ok || d.Code != analyze.CodeMoveWithBorrows {
		t.Errorf("loc2 should be MOVE_WITH_ACTIVE_BORROWS, got %+v", byLoc[2])
	}
	if _, ok := byLoc[3]; ok {
		t.Errorf("loc3 end r should be legal, got %+v", byLoc[3])
	}
	if _, ok := byLoc[4]; ok {
		t.Errorf("loc4 move after borrow ended should be legal")
	}
	if d, ok := byLoc[6]; !ok || d.Code != analyze.CodeEndNotReference {
		t.Errorf("loc6 end B (owner) should be END_TARGET_IS_OWNER, got %+v", byLoc[6])
	}

	// Move target must be unbound; move source must be an owner.
	badTarget := map[string]any{"program": []any{"own A", "own B", "move A as B"}}
	if rep := analyze.Analyze(prepareInput(t, badTarget)); len(rep.Diagnostics) != 1 || rep.Diagnostics[0].Code != analyze.CodeMoveTargetBound {
		t.Fatalf("move to bound name should yield MOVE_TARGET_ALREADY_BOUND: %+v", rep.Diagnostics)
	}
	badSource := map[string]any{"program": []any{"own A", "shared A as r", "move r as C"}}
	if rep := analyze.Analyze(prepareInput(t, badSource)); len(rep.Diagnostics) != 1 || rep.Diagnostics[0].Code != analyze.CodeMoveSourceNotOwner {
		t.Fatalf("move from reference should yield MOVE_SOURCE_NOT_OWNER: %+v", rep.Diagnostics)
	}

	// Ownership can move to a fresh name and back to the released old name.
	okMove := map[string]any{"program": []any{"own A", "move A as B", "move B as A", "read A"}}
	if rep := analyze.Analyze(prepareInput(t, okMove)); len(rep.Diagnostics) != 0 {
		t.Fatalf("move chain should be legal: %+v", rep.Diagnostics)
	}

	// Rebinding an ended reference name is allowed.
	prog2 := map[string]any{
		"program": []any{
			"own A", "shared A as r", "end r", "shared A as r", "read r", "end r",
		},
	}
	rep2 := analyze.Analyze(prepareInput(t, prog2))
	if len(rep2.Diagnostics) != 0 {
		t.Fatalf("rebinding ended reference name should be legal: %+v", rep2.Diagnostics)
	}

	// Two shared references coexist and owner read stays legal.
	shared := map[string]any{"program": []any{
		"own A", "shared A as r", "shared A as s", "read r", "read A", "read s",
	}}
	if rep := analyze.Analyze(prepareInput(t, shared)); len(rep.Diagnostics) != 0 {
		t.Fatalf("shared coexistence should be legal: %+v", rep.Diagnostics)
	}
}

func TestParseErrors(t *testing.T) {
	bad := map[string]any{"program": []any{"own A", "frobnicate A"}}
	var p lang.Program
	raw, _ := json.Marshal(bad)
	_ = json.Unmarshal(raw, &p)
	if err := lang.Prepare(&p); err == nil {
		t.Fatal("unknown instruction should fail preparation")
	}
	badFlags := map[string]any{"flags": []string{"a", "b", "c", "d", "e", "f", "g", "h", "i"}, "program": []any{"own A"}}
	raw2, _ := json.Marshal(badFlags)
	var p2 lang.Program
	_ = json.Unmarshal(raw2, &p2)
	if err := lang.Prepare(&p2); err == nil {
		t.Fatal("more than 8 flags should fail")
	}
}

func hasName(xs []string, want string) bool {
	for _, x := range xs {
		if x == want {
			return true
		}
	}
	return false
}

func containsStr(s, sub string) bool {
	return len(s) >= len(sub) && (func() bool {
		for i := 0; i+len(sub) <= len(s); i++ {
			if s[i:i+len(sub)] == sub {
				return true
			}
		}
		return false
	})()
}
