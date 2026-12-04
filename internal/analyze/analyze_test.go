package analyze

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"borrowcheck/internal/lang"
)

func loadMaterial(t *testing.T, name string) lang.Doc {
	t.Helper()
	// go test runs with the package directory as cwd.
	path := filepath.Join("..", "..", "materials", name)
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read %s: %v", path, err)
	}
	var doc lang.Doc
	if err := json.Unmarshal(b, &doc); err != nil {
		t.Fatalf("parse %s: %v", name, err)
	}
	return doc
}

func loadCases(t *testing.T) map[string]lang.Doc {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "materials", "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var data struct {
		Cases []struct {
			Name   string   `json:"name"`
			Input  lang.Doc `json:"input"`
			Expect string   `json:"expected"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(b, &data); err != nil {
		t.Fatal(err)
	}
	out := map[string]lang.Doc{}
	for _, c := range data.Cases {
		out[c.Name] = c.Input
	}
	return out
}

func diagAt(res *Analysis, path string) *Diagnostic {
	for i := range res.Diagnostics {
		if res.Diagnostics[i].Loc.Path == path {
			return &res.Diagnostics[i]
		}
	}
	return nil
}

func TestMaterialCasesGolden(t *testing.T) {
	cases := loadCases(t)

	normal := cases["normal"]
	res, err := Run(&normal)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 0 {
		t.Fatalf("normal: expected 0 diagnostics, got %+v", res.Diagnostics)
	}

	ce := cases["counterexample"]
	res, err = Run(&ce)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 1 {
		t.Fatalf("counterexample: expected 1 diagnostic, got %d", len(res.Diagnostics))
	}
	d := diagAt(res, "program[3]")
	if d == nil || d.Code != CodeFrozenByChild {
		t.Fatalf("expected FROZEN_BY_CHILD at program[3], got %+v", res.Diagnostics)
	}
	if d.Loc.Seq != 4 || d.Loc.Text != "write p" {
		t.Fatalf("loc = %+v", d.Loc)
	}
	if len(d.Witness.Assignment) != 0 {
		t.Fatalf("flag-less witness must be empty: %+v", d.Witness.Assignment)
	}
	if got := d.Chain[0].Name + ">" + d.Chain[1].Name + ">" + d.Chain[2].Name; got != "A>p>c" {
		t.Fatalf("chain = %s", got)
	}
	if d.Chain[1].Status != "frozen" {
		t.Fatalf("p must be frozen in chain, status=%s", d.Chain[1].Status)
	}

	rec := cases["recovery"]
	res, err = Run(&rec)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 0 {
		t.Fatalf("recovery: expected 0 diagnostics (correlated paths), got %+v", res.Diagnostics)
	}
	if res.Valuations != 2 || res.Summary.ValuationsClean != 2 {
		t.Fatalf("valuations=%d clean=%d", res.Valuations, res.Summary.ValuationsClean)
	}
}

func TestBorrowProgramMinimalWitness(t *testing.T) {
	doc := loadMaterial(t, "borrow-program.json")
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 1 {
		t.Fatalf("expected 1 diag, got %d", len(res.Diagnostics))
	}
	d := res.Diagnostics[0]
	if d.Loc.Path != "program[4]" || d.Code != CodeFrozenByChild {
		t.Fatalf("unexpected diag %+v", d)
	}
	if d.Witness.Assignment["b"] != false || len(d.Witness.Assignment) != 1 {
		t.Fatalf("minimal witness must be {b:false}, got %+v", d.Witness.Assignment)
	}
	if d.Witness.Condition != "!b" || d.Witness.Index != 0 {
		t.Fatalf("condition=%q index=%d", d.Witness.Condition, d.Witness.Index)
	}
	if d.Chain[0].Name != "B" {
		t.Fatalf("the b=false witness chain must root at B, got %+v", d.Chain)
	}
	// The same location also triggers under b=true; both assignments are hits.
	if len(d.Hits) != 2 {
		t.Fatalf("expected 2 triggering valuations, got %d", len(d.Hits))
	}
}

func TestSharedCoexistenceAndOwnerRead(t *testing.T) {
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "shared A as s"},
		{Text: "read r"},
		{Text: "read A"},
		{Text: "end r"},
		{Text: "read s"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 0 {
		t.Fatalf("shared coexistence should be legal: %+v", res.Diagnostics)
	}
}

func TestOwnerWriteRequiresNoBorrows(t *testing.T) {
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "write A"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	d := diagAt(res, "program[2]")
	if d == nil || d.Code != CodeOwnerWriteBorrows {
		t.Fatalf("expected OWNER_WRITE_HAS_BORROWS, got %+v", res.Diagnostics)
	}
}

func TestMoveRules(t *testing.T) {
	// Move while a borrow exists is rejected and state is unchanged.
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "move A as B"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	d := diagAt(res, "program[2]")
	if d == nil || d.Code != CodeMoveHasBorrows {
		t.Fatalf("expected MOVE_HAS_BORROWS, got %+v", res.Diagnostics)
	}
	tr, err := RunTrace(&doc, map[string]bool{})
	if err != nil {
		t.Fatal(err)
	}
	moveStep := tr.Steps[2]
	if moveStep.Ok {
		t.Fatal("failed move must be recorded as not ok")
	}
	if len(moveStep.State.Bindings) != 2 || moveStep.State.Bindings[0].Status != "owner" {
		t.Fatalf("illegal move must not change state: %+v", moveStep.State.Bindings)
	}

	// After ending the borrow, move succeeds and the new owner name works.
	ok := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "end r"},
		{Text: "move A as B"},
		{Text: "read B"},
	}}
	res, err = Run(&ok)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 0 {
		t.Fatalf("move after end should be legal: %+v", res.Diagnostics)
	}

	// Target name must be unbound.
	bound := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "own B"},
		{Text: "move A as B"},
	}}
	res, err = Run(&bound)
	if err != nil {
		t.Fatal(err)
	}
	d = diagAt(res, "program[2]")
	if d == nil || d.Code != CodeMoveTargetBound {
		t.Fatalf("expected MOVE_TARGET_BOUND, got %+v", res.Diagnostics)
	}

	// Move source must be an owner.
	notOwner := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "move r as B"},
	}}
	res, err = Run(&notOwner)
	if err != nil {
		t.Fatal(err)
	}
	d = diagAt(res, "program[2]")
	if d == nil || d.Code != CodeMoveSourceNotOwner {
		t.Fatalf("expected MOVE_SOURCE_NOT_OWNER, got %+v", res.Diagnostics)
	}
}

func TestNameReuseAfterEndAndNoScope(t *testing.T) {
	// Ended reference name can be rebound.
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "end r"},
		{Text: "mut A as r"},
		{Text: "write r"},
		{Text: "end r"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Diagnostics) != 0 {
		t.Fatalf("rebinding ended name should be legal: %+v", res.Diagnostics)
	}

	// Same active name cannot be overwritten.
	dup := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as r"},
		{Text: "mut A as r"},
	}}
	res, err = Run(&dup)
	if err != nil {
		t.Fatal(err)
	}
	d := diagAt(res, "program[2]")
	if d == nil || d.Code != CodeNameAlreadyBound {
		t.Fatalf("expected NAME_ALREADY_BOUND, got %+v", res.Diagnostics)
	}

	// if does not create a scope: a binding from the taken branch survives.
	scoped := lang.Doc{Flags: []string{"b"}, Program: []lang.Node{
		{Text: "own A"},
		{IsIf: true, If: "b", Then: []lang.Node{{Text: "own X"}}, Else: []lang.Node{}},
		{Text: "read X"},
	}}
	tTrue, err := RunTrace(&scoped, map[string]bool{"b": true})
	if err != nil {
		t.Fatal(err)
	}
	last := tTrue.Steps[len(tTrue.Steps)-1]
	if !last.Ok {
		t.Fatalf("b=true: branch binding X must be visible after if: %s", last.Message)
	}
	tFalse, err := RunTrace(&scoped, map[string]bool{"b": false})
	if err != nil {
		t.Fatal(err)
	}
	last = tFalse.Steps[len(tFalse.Steps)-1]
	if last.Ok || last.Code != CodeNameNotBound {
		t.Fatalf("b=false: X was never bound, expected NAME_NOT_BOUND, got ok=%v code=%s", last.Ok, last.Code)
	}
}

func TestExclusiveRootConflictsAndMutFromShared(t *testing.T) {
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "mut A as p"},
		{Text: "shared A as q"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	d := diagAt(res, "program[2]")
	if d == nil || d.Code != CodeExclusiveSharedConflict {
		t.Fatalf("expected EXCLUSIVE_ROOT_CONFLICT_SHARED, got %+v", res.Diagnostics)
	}

	doc2 := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as s"},
		{Text: "mut A as p"},
	}}
	res, err = Run(&doc2)
	if err != nil {
		t.Fatal(err)
	}
	d = diagAt(res, "program[2]")
	if d == nil || d.Code != CodeExclusiveMutConflict {
		t.Fatalf("expected EXCLUSIVE_ROOT_CONFLICT_OTHER, got %+v", res.Diagnostics)
	}

	doc3 := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "shared A as s"},
		{Text: "mut s as c"},
	}}
	res, err = Run(&doc3)
	if err != nil {
		t.Fatal(err)
	}
	d = diagAt(res, "program[2]")
	if d == nil || d.Code != CodeMutFromShared {
		t.Fatalf("expected MUT_FROM_SHARED, got %+v", res.Diagnostics)
	}
}

func TestEndParentWithChildrenRejected(t *testing.T) {
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "mut A as p"},
		{Text: "mut p as c"},
		{Text: "end p"},
	}}
	res, err := Run(&doc)
	if err != nil {
		t.Fatal(err)
	}
	d := diagAt(res, "program[3]")
	if d == nil || d.Code != CodeEndHasChildren {
		t.Fatalf("expected END_HAS_ACTIVE_CHILDREN, got %+v", res.Diagnostics)
	}
}

func TestIllegalInstructionLeavesStateAndContinues(t *testing.T) {
	// The frozen write at step 4 must not mutate anything; end c / end p then
	// succeed and the trace completes with only the one recorded violation.
	doc := caseByNameForTest(t, "counterexample")
	tr, err := RunTrace(&doc, map[string]bool{})
	if err != nil {
		t.Fatal(err)
	}
	bad := 0
	for _, s := range tr.Steps {
		if !s.Ok {
			bad++
		}
	}
	if bad != 1 {
		t.Fatalf("expected exactly 1 failed step, got %d", bad)
	}
	if tr.Steps[4].Path != "program[4]" || !tr.Steps[4].Ok {
		t.Fatalf("step 5 should be end c and legal: %+v", tr.Steps[4])
	}
}

func caseByNameForTest(t *testing.T, name string) lang.Doc {
	t.Helper()
	return loadCases(t)[name]
}
