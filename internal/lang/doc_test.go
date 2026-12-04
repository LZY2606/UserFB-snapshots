package lang

import (
	"strings"
	"testing"
)

func TestParseCondPrecedenceAndEvaluation(t *testing.T) {
	c, err := ParseCond("a or b and c")
	if err != nil {
		t.Fatal(err)
	}
	// and binds tighter than or: a or (b and c)
	if !c.Expr.Eval(map[string]bool{"a": true, "b": false, "c": false}) {
		t.Fatal("a=true must make the expression true")
	}
	if c.Expr.Eval(map[string]bool{"a": false, "b": true, "c": false}) {
		t.Fatal("b=true,c=false: b and c is false, whole expression false")
	}
	if !c.Expr.Eval(map[string]bool{"a": false, "b": true, "c": true}) {
		t.Fatal("b=c=true must make b and c true")
	}
	p, err := ParseCond("(a or b) and not c")
	if err != nil {
		t.Fatal(err)
	}
	if !p.Expr.Eval(map[string]bool{"a": false, "b": true, "c": false}) {
		t.Fatal("(a or b) and not c should be true")
	}
	if p.Expr.Eval(map[string]bool{"a": true, "b": false, "c": true}) {
		t.Fatal("c=true makes not c false")
	}
	if got := uniqueSortedRefs(c.Refs); len(got) != 3 || got[0] != "a" || got[1] != "b" || got[2] != "c" {
		t.Fatalf("refs sorted = %v", got)
	}
	if _, err := ParseCond("a and"); err == nil {
		t.Fatal("trailing operator must be a parse error")
	}
	if _, err := ParseCond("a == b"); err == nil {
		t.Fatal("unknown syntax must be a parse error")
	}
}

func TestEnumerateAssignmentsOrder(t *testing.T) {
	got := EnumerateAssignments([]string{"a", "b"})
	want := []map[string]bool{
		{"a": false, "b": false},
		{"a": false, "b": true},
		{"a": true, "b": false},
		{"a": true, "b": true},
	}
	if len(got) != len(want) {
		t.Fatalf("count = %d", len(got))
	}
	for i := range want {
		for k, v := range want[i] {
			if got[i][k] != v {
				t.Fatalf("assignment %d = %v, want %v", i, got[i], want[i])
			}
		}
	}
}

func TestParseInstr(t *testing.T) {
	cases := []struct {
		line string
		op   string
		args []string
	}{
		{"own A", "own", []string{"A"}},
		{"shared A as r", "shared", []string{"A", "as", "r"}},
		{"mut p as c", "mut", []string{"p", "as", "c"}},
		{"write p", "write", []string{"p"}},
		{"end s", "end", []string{"s"}},
		{"move A as B", "move", []string{"A", "as", "B"}},
	}
	for _, tc := range cases {
		in, err := ParseInstr(tc.line)
		if err != nil {
			t.Fatalf("%q: %v", tc.line, err)
		}
		if in.Op != tc.op || strings.Join(in.Args, ",") != strings.Join(tc.args, ",") {
			t.Fatalf("%q -> %+v", tc.line, in)
		}
	}
	for _, bad := range []string{"", "frob A", "own", "shared A r", "read a b", "own 1bad"} {
		if _, err := ParseInstr(bad); err == nil {
			t.Fatalf("expected parse error for %q", bad)
		}
	}
}

func TestFingerprintCanonical(t *testing.T) {
	d1 := &Doc{Flags: []string{"b", "a"}, Program: []Node{
		{Text: "own   A"},
		{IsIf: true, If: "b  and  c", Then: []Node{{Text: "mut A as r"}}, Else: []Node{{Text: "mut B as r"}}},
	}}
	d2 := &Doc{Flags: []string{"a", "b"}, Program: []Node{
		{Text: "own A"},
		{IsIf: true, If: "b and c", Then: []Node{{Text: "mut A as r"}}, Else: []Node{{Text: "mut B as r"}}},
	}}
	c1 := CanonicalText(d1)
	c2 := CanonicalText(d2)
	if c1 != c2 {
		t.Fatalf("canonical text should normalize whitespace and flag order\n%q\n%q", c1, c2)
	}
	if !strings.HasPrefix(c1, FingerprintVersion+"\nFLAGS:a,b\n") {
		t.Fatalf("canonical header wrong:\n%s", c1)
	}
	if Fingerprint(d1) != Fingerprint(d2) {
		t.Fatal("fingerprints must match for semantically identical docs")
	}
	d3 := &Doc{Program: []Node{{Text: "own C"}}}
	if Fingerprint(d1) == Fingerprint(d3) {
		t.Fatal("different programs must hash differently")
	}
}

func TestValidateLimits(t *testing.T) {
	flags := make([]string, MaxFlags+1)
	for i := range flags {
		flags[i] = "f" + string(rune('a'+i))
	}
	d := &Doc{Flags: flags, Program: []Node{{Text: "own A"}}}
	err := Validate(d)
	if err == nil || !strings.Contains(err.Error(), "最多 8") {
		t.Fatalf("expected flag limit error, got %v", err)
	}
	bad := &Doc{Program: []Node{{Text: "bogus instruction"}}}
	if err := Validate(bad); err == nil {
		t.Fatal("invalid instruction must fail validation")
	}
}

func TestAssignLocationsPathsAndSeq(t *testing.T) {
	d := &Doc{Program: []Node{
		{Text: "own A"},
		{IsIf: true, If: "b", Then: []Node{{Text: "mut A as r"}}, Else: []Node{{Text: "mut B as r"}}},
		{Text: "write r"},
	}}
	AssignLocations(d)
	if d.Program[0].Path != "program[0]" || d.Program[0].Seq != 1 {
		t.Fatalf("leaf loc = %+v", d.Program[0])
	}
	if d.Program[1].Path != "program[1]" {
		t.Fatalf("if path = %s", d.Program[1].Path)
	}
	then := d.Program[1].Then[0]
	elseN := d.Program[1].Else[0]
	if then.Path != "program[1].then[0]" || then.Seq != 2 {
		t.Fatalf("then loc = %+v", then)
	}
	if elseN.Path != "program[1].else[0]" || elseN.Seq != 3 {
		t.Fatalf("else loc = %+v", elseN)
	}
	if d.Program[2].Seq != 4 {
		t.Fatalf("last leaf seq = %d, want 4", d.Program[2].Seq)
	}
}
