package grammar

import "testing"

func TestBuildValidation(t *testing.T) {
	if _, err := Build(Input{
		Terminals: []string{"a"}, Nonterminals: []string{"S"}, Start: "S",
		Rules: []Rule{{ID: "r1", LHS: "S", Rhs: []string{"$"}}},
	}); err == nil {
		t.Fatal("reserved EOF in rhs must be rejected")
	}
	if _, err := Build(Input{
		Terminals: []string{"a"}, Nonterminals: []string{"a", "S"}, Start: "S",
		Rules: []Rule{{ID: "r1", LHS: "S", Rhs: []string{"a"}}},
	}); err == nil {
		t.Fatal("symbol declared as both terminal and nonterminal must be rejected")
	}
	if _, err := Build(Input{
		Terminals: []string{"a"}, Nonterminals: []string{"S"}, Start: "S",
		Rules: []Rule{{ID: "r1", LHS: "S", Rhs: []string{"x"}}},
	}); err == nil {
		t.Fatal("undeclared symbol must be rejected")
	}
}

func TestNullableAndFirst(t *testing.T) {
	// Indirect nullability: C -> eps, B -> C, A -> B.
	g, err := Build(Input{
		Terminals:    []string{"x"},
		Nonterminals: []string{"S", "A", "B", "C"},
		Start:        "S",
		Rules: []Rule{
			{ID: "s", LHS: "S", Rhs: []string{"A", "x"}},
			{ID: "ab", LHS: "A", Rhs: []string{"B"}},
			{ID: "bc", LHS: "B", Rhs: []string{"C"}},
			{ID: "ce", LHS: "C", Rhs: []string{}},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	for _, nt := range []string{"A", "B", "C"} {
		if !g.Nullable(nt) {
			t.Errorf("%s should be nullable", nt)
		}
	}
	if g.Nullable("S") {
		t.Error("S is not nullable")
	}
	// FIRST(A B x) with A,B nullable must include x.
	got := g.FirstOfSeq([]string{"A", "B", "x"}, map[string]bool{EOF: true})
	if !got["x"] {
		t.Errorf("FIRST(A B x) missing x: %v", got)
	}
	// Fully nullable sequence passes the added lookahead through.
	got = g.FirstOfSeq([]string{"A", "B"}, map[string]bool{EOF: true})
	if !got[EOF] {
		t.Errorf("FIRST(A B) missing inherited EOF: %v", got)
	}
}

func TestLeftRecursionConverges(t *testing.T) {
	g, err := Build(Input{
		Terminals:    []string{"+", "id"},
		Nonterminals: []string{"E"},
		Start:        "E",
		Rules: []Rule{
			{ID: "e1", LHS: "E", Rhs: []string{"E", "+", "E"}},
			{ID: "e2", LHS: "E", Rhs: []string{"id"}},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	first := g.FirstSet("E")
	if !first["id"] || len(first) != 1 {
		t.Fatalf("unexpected FIRST(E): %v", first)
	}
}
