package checker

import (
	"strings"
	"testing"
)

func parseProgram(t *testing.T, raw RawProgram) *Program {
	t.Helper()
	p, err := Parse(raw)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	return p
}

func evalProgram(t *testing.T, raw RawProgram, values map[string]bool) *Trace {
	t.Helper()
	p := parseProgram(t, raw)
	return Eval(p, values)
}

func firstViolation(t *testing.T, raw RawProgram) Violation {
	t.Helper()
	tr := evalProgram(t, raw, map[string]bool{})
	if len(tr.Violations) == 0 {
		t.Fatalf("expected a violation")
	}
	return tr.Violations[0]
}

func TestOwnerSharedCoexist(t *testing.T) {
	tr := evalProgram(t, RawProgram{Program: []interface{}{
		"own A", "shared A as r", "shared A as s", "read r", "read s", "read A",
	}}, nil)
	if !tr.Legal {
		t.Fatalf("shared borrows must coexist and owner stays readable: %+v", tr.Violations)
	}
}

func TestSharedIsReadOnly(t *testing.T) {
	v := firstViolation(t, RawProgram{Program: []interface{}{"own A", "shared A as r", "write r"}})
	if v.Code != CodeSharedWrite {
		t.Fatalf("want %s got %s", CodeSharedWrite, v.Code)
	}
}

func TestExclusiveRootExcludesOtherRoots(t *testing.T) {
	cases := [][]string{
		{"own A", "mut A as p", "shared A as s"},
		{"own A", "shared A as s", "mut A as p"},
		{"own A", "mut A as p", "mut A as q"},
		{"own A", "mut A as p", "read A"},
	}
	for _, prog := range cases {
		tr := evalProgram(t, RawProgram{Program: strSlice(prog)}, nil)
		if tr.Legal {
			t.Errorf("program should be illegal: %v", prog)
		}
	}
}

func TestSharedChildDoesNotFreeze(t *testing.T) {
	// A shared ref is read-only and never frozen by its children; an
	// exclusive ref with a shared child is frozen (it has a live child).
	tr := evalProgram(t, RawProgram{Program: []interface{}{
		"own A", "shared A as r", "shared r as s", "read r",
	}}, nil)
	if !tr.Legal {
		t.Fatalf("shared refs are not frozen by children: %+v", tr.Violations)
	}
	// A shared child still freezes an exclusive parent: the requirement says
	// "any child" freezes the parent, and only a shared parent is exempt.
	tr = evalProgram(t, RawProgram{Program: []interface{}{
		"own A", "mut A as p", "shared p as s", "read p",
	}}, nil)
	if len(tr.Violations) != 1 || tr.Violations[0].Code != CodeFrozen {
		t.Fatalf("expected FROZEN read p, got %+v", tr.Violations)
	}
}

func TestFrozenParentRestoresAfterAllChildrenEnd(t *testing.T) {
	tr := evalProgram(t, RawProgram{Program: []interface{}{
		"own A", "mut A as p", "mut p as c", "mut p as d", "write p",
		"end c", "write p", "end d", "write p",
	}}, nil)
	if tr.Legal {
		t.Fatalf("write p with two live children must be illegal")
	}
	// Two violations: with c alive and with d alive after c ends.
	if len(tr.Violations) != 2 {
		t.Fatalf("expected two freeze violations, got %+v", tr.Violations)
	}
	// The final write p (after both ends) is legal and the trace stops
	// reporting violations there.
	last := tr.Steps[len(tr.Steps)-1]
	if last.Action != "ok" {
		t.Fatalf("write p after both children end must be legal: %+v", last)
	}
}

func TestEndParentWithLiveChild(t *testing.T) {
	v := firstViolation(t, RawProgram{Program: []interface{}{"own A", "mut A as p", "mut p as c", "end p"}})
	if v.Code != CodeEndChildren {
		t.Fatalf("want %s got %s", CodeEndChildren, v.Code)
	}
	if len(v.Chain) != 3 || strings.Join(v.Chain, ">") != "A>p>c" {
		t.Fatalf("expected chain A>p>c, got %v", v.Chain)
	}
}

func TestMoveRules(t *testing.T) {
	ok := evalProgram(t, RawProgram{Program: []interface{}{"own A", "move A as B", "shared B as r", "read B", "end r"}}, nil)
	if !ok.Legal {
		t.Fatalf("move without borrows must be legal: %+v", ok.Violations)
	}
	if tr := evalProgram(t, RawProgram{Program: []interface{}{"own A", "move A as B", "read A"}}, nil); tr.Legal {
		t.Fatalf("old name must be unbound after move")
	}
	if v := firstViolation(t, RawProgram{Program: []interface{}{"own A", "shared A as r", "move A as B"}}); v.Code != CodeBorrowed {
		t.Fatalf("moving a borrowed owner must be BORROWED, got %s", v.Code)
	}
	if v := firstViolation(t, RawProgram{Program: []interface{}{"own A", "own B", "move A as B"}}); v.Code != CodeNameBusy {
		t.Fatalf("move destination must be unbound, got %s", v.Code)
	}
	if v := firstViolation(t, RawProgram{Program: []interface{}{"own A", "mut A as r", "move r as s"}}); v.Code != CodeMoveRef {
		t.Fatalf("only owners can be moved, got %s", v.Code)
	}
}

func TestNameNamespaceAndRebinding(t *testing.T) {
	if tr := evalProgram(t, RawProgram{Program: []interface{}{"own A", "shared A as r", "end r", "own r"}}, nil); !tr.Legal {
		t.Fatalf("ended ref name may be rebound")
	}
	if tr := evalProgram(t, RawProgram{Program: []interface{}{"own A", "shared A as r", "shared A as r"}}, nil); tr.Legal {
		t.Fatalf("live name must not be overwritten")
	}
	if tr := evalProgram(t, RawProgram{Program: []interface{}{"own A", "own A"}}, nil); tr.Legal {
		t.Fatalf("live owner name must not be overwritten")
	}
}

func TestIllegalInstructionDoesNotChangeState(t *testing.T) {
	tr := evalProgram(t, RawProgram{Program: []interface{}{
		"own A", "shared A as r", "write r", "end r", "read A",
	}}, nil)
	if len(tr.Violations) != 1 {
		t.Fatalf("exactly one violation expected, got %+v", tr.Violations)
	}
	if tr.Steps[len(tr.Steps)-1].Action != "ok" {
		t.Fatalf("state after the illegal write must still allow end r and read A")
	}
}

func TestAssignmentsOrderAndWitness(t *testing.T) {
	raw := RawProgram{Flags: []string{"b", "a"}, Program: []interface{}{
		"own A",
		map[string]interface{}{"if": "a", "then": []interface{}{"shared A as r"}, "else": []interface{}{"mut A as r"}},
		"write r",
	}}
	res, err := Analyze(raw)
	if err != nil {
		t.Fatal(err)
	}
	if res.Checked != 4 {
		t.Fatalf("2 flags means 4 assignments, got %d", res.Checked)
	}
	// Assignment order is by sorted flag IDs with false < true: a=false,b=false
	// first.
	if len(res.Assignments) != 4 || res.Assignments[0].Display != "a=false, b=false" {
		t.Fatalf("unexpected order: %+v", res.Assignments)
	}
	if len(res.Diagnostics) != 1 {
		t.Fatalf("one diagnostic position, got %+v", res.Diagnostics)
	}
	d := res.Diagnostics[0]
	if d.Witness.Display != "a=true" {
		t.Fatalf("b must be relaxed, got %q", d.Witness.Display)
	}
	if d.Occurrences != 2 {
		t.Fatalf("violation on a=true,b=false and a=true,b=true: got %d", d.Occurrences)
	}
	if !d.Verified {
		t.Fatalf("witness must replay: %s", d.VerifyNote)
	}
}

func TestBranchesAreNotJoined(t *testing.T) {
	// r refers to A on one path and B on the other; writing either owner is
	// legal on its own path. A naive join would report a conflict.
	raw := RawProgram{Flags: []string{"b"}, Program: []interface{}{
		"own A", "own B",
		map[string]interface{}{"if": "b", "then": []interface{}{"mut A as r"}, "else": []interface{}{"mut B as r"}},
		map[string]interface{}{"if": "b", "then": []interface{}{"write B"}, "else": []interface{}{"write A"}},
	}}
	res, err := Analyze(raw)
	if err != nil {
		t.Fatal(err)
	}
	if !res.Legal {
		t.Fatalf("branch-conditional borrows must not be joined into a warning: %+v", res.Diagnostics)
	}
}

func TestConditionEval(t *testing.T) {
	raw := RawProgram{Flags: []string{"a", "b"}, Program: []interface{}{
		"own A",
		map[string]interface{}{"if": map[string]interface{}{"and": []interface{}{"a", map[string]interface{}{"not": "b"}}}, "then": []interface{}{"read A"}},
	}}
	p := parseProgram(t, raw)
	for _, vals := range Assignments(p.Flags) {
		tr := Eval(p, vals)
		want := vals["a"] && !vals["b"]
		tookThen := false
		for _, s := range tr.Steps {
			if s.Action == "branch" {
				tookThen = s.TakeThen != nil && *s.TakeThen
			}
		}
		if tookThen != want {
			t.Fatalf("cond %v: tookThen=%v want=%v", vals, tookThen, want)
		}
	}
}

func TestLimits(t *testing.T) {
	flags := make([]string, 0, 9)
	for i := 0; i < 9; i++ {
		flags = append(flags, string(rune('a'+i)))
	}
	if _, err := Parse(RawProgram{Flags: flags, Program: []interface{}{"own A"}}); err == nil {
		t.Fatalf("more than 8 flags must be rejected")
	}
	prog := make([]interface{}, 0, 151)
	for i := 0; i < 151; i++ {
		prog = append(prog, "read A")
	}
	if _, err := Parse(RawProgram{Program: prog}); err == nil {
		t.Fatalf("more than 150 instructions must be rejected")
	}
}

func TestParseTextForms(t *testing.T) {
	cases := map[string]Instruction{
		"own A":         {Kind: "own", Src: "A"},
		"shared A as r": {Kind: "shared", Src: "A", Dst: "r"},
		"mut p as c":    {Kind: "mut", Src: "p", Dst: "c"},
		"read A":        {Kind: "read", Src: "A"},
		"write A":       {Kind: "write", Src: "A"},
		"move A as B":   {Kind: "move", Src: "A", Dst: "B"},
		"end r":         {Kind: "end", Src: "r"},
	}
	for text, want := range cases {
		got, err := parseTextInstruction(text, 0)
		if err != nil {
			t.Fatalf("%q: %v", text, err)
		}
		got.Line, got.Text = 0, ""
		if got.Kind != want.Kind || got.Src != want.Src || got.Dst != want.Dst {
			t.Fatalf("%q parsed as %+v, want %+v", text, got, want)
		}
	}
	for _, bad := range []string{"own", "shared A", "read", "move A B", "foo A"} {
		if _, err := parseTextInstruction(bad, 0); err == nil {
			t.Fatalf("%q must be rejected", bad)
		}
	}
}

func strSlice(in []string) []interface{} {
	out := make([]interface{}, len(in))
	for i, s := range in {
		out[i] = s
	}
	return out
}
