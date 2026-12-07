package parser

import (
	"testing"

	"lralr/internal/grammar"
	"lralr/internal/lr"
)

func analyze(t *testing.T, in grammar.Input) *lr.Analysis {
	t.Helper()
	g, err := grammar.Build(in)
	if err != nil {
		t.Fatal(err)
	}
	an, err := lr.Build(g)
	if err != nil {
		t.Fatal(err)
	}
	return an
}

var classicInput = grammar.Input{
	Terminals:    []string{"a", "b", "c", "d", "e"},
	Nonterminals: []string{"S", "A", "B"},
	Start:        "S",
	Rules: []grammar.Rule{
		{ID: "s1", LHS: "S", Rhs: []string{"a", "A", "d"}},
		{ID: "s2", LHS: "S", Rhs: []string{"b", "A", "e"}},
		{ID: "s3", LHS: "S", Rhs: []string{"a", "B", "e"}},
		{ID: "s4", LHS: "S", Rhs: []string{"b", "B", "d"}},
		{ID: "a1", LHS: "A", Rhs: []string{"c"}},
		{ID: "b1", LHS: "B", Rhs: []string{"c"}},
	},
}

func TestConflictStopsAndNeverAutoPicks(t *testing.T) {
	an := analyze(t, classicInput)
	eng, err := NewEngine(an, "lalr")
	if err != nil {
		t.Fatal(err)
	}
	tr := eng.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "conflict" || tr.Conflict == nil {
		t.Fatalf("expected conflict stop, got status %s", tr.Status)
	}
	if len(tr.Conflict.Candidates) != 2 {
		t.Fatalf("expected both reduce candidates visible, got %d", len(tr.Conflict.Candidates))
	}
	last := tr.Steps[len(tr.Steps)-1]
	if last.Kind != "conflict" || last.Chosen != nil {
		t.Fatal("trace must stop without choosing a candidate")
	}
}

func TestIdentityResolutionContinuesAndStaleNumberCannotBind(t *testing.T) {
	an := analyze(t, classicInput)
	eng, _ := NewEngine(an, "lalr")
	stop := eng.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals)).Conflict
	eng.SetResolutions([]Resolution{{
		StateIdentity: stop.StateIdentity,
		Lookahead:     stop.Lookahead,
		Kind:          "reduce",
		RuleID:        "a1",
	}})
	tr := eng.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "accepted" {
		t.Fatalf("explicit resolution should reach accept, got %s: %+v", tr.Status, tr.Conflict)
	}
	if !tr.Steps[2].ResolutionApplied {
		t.Error("the reduce step should be marked as an explicit resolution")
	}

	// A resolution carrying a state number-like but unknown identity must
	// never bind to whatever state happens to have that number now.
	eng.SetResolutions([]Resolution{{
		StateIdentity: "stale-identity-that-does-not-exist",
		Lookahead:     stop.Lookahead,
		Kind:          "reduce",
		RuleID:        "a1",
	}})
	tr = eng.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "conflict" {
		t.Fatalf("unmatched identity must leave the conflict unresolved, got %s", tr.Status)
	}

	// The same identity on the canonical LR(1) table does not match the
	// LALR core id, proving identity is table/content specific, not numeric.
	eng1, _ := NewEngine(an, "lr1")
	eng1.SetResolutions([]Resolution{{
		StateIdentity: stop.StateIdentity, // LALR core id
		Lookahead:     "d",
		Kind:          "reduce",
		RuleID:        "a1",
	}})
	tr = eng1.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "accepted" {
		// LR(1) has no conflict anyway, but the run must still accept; the
		// stale resolution simply never fires.
		t.Fatalf("LR(1) parse should accept without needing the LALR key, got %s", tr.Status)
	}
}

func TestCanonicalTableParsesWithoutConflict(t *testing.T) {
	an := analyze(t, classicInput)
	eng, _ := NewEngine(an, "lr1")
	tr := eng.Run([]string{"a", "c", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "accepted" {
		t.Fatalf("LR(1) replay should accept, got %s", tr.Status)
	}
	// Every stack frame must hold consistent state numbers with its action.
	for _, s := range tr.Steps {
		for _, f := range s.StackAfter {
			if f.State < 0 || f.State >= len(an.Canonical.States) {
				t.Fatalf("step %d references out-of-range state %d", s.Index, f.State)
			}
		}
	}
}

func TestEpsilonEmptyInput(t *testing.T) {
	in := grammar.Input{
		Terminals:    []string{"a"},
		Nonterminals: []string{"S", "A"},
		Start:        "S",
		Rules: []grammar.Rule{
			{ID: "r1", LHS: "S", Rhs: []string{"A"}},
			{ID: "r2", LHS: "A", Rhs: []string{"a", "A"}},
			{ID: "r3", LHS: "A", Rhs: []string{}},
		},
	}
	an := analyze(t, in)
	eng, _ := NewEngine(an, "lr1")
	tr := eng.Run(nil, validSet(in.Terminals))
	if tr.Status != "accepted" || len(tr.Steps) != 3 {
		t.Fatalf("empty input should accept in 3 steps, got status %s steps %d", tr.Status, len(tr.Steps))
	}
	kinds := []string{tr.Steps[0].Kind, tr.Steps[1].Kind, tr.Steps[2].Kind}
	want := []string{"reduce", "reduce", "accept"}
	for i := range want {
		if kinds[i] != want[i] {
			t.Fatalf("step kinds = %v, want %v", kinds, want)
		}
	}
}

func TestLexicalErrorRejected(t *testing.T) {
	an := analyze(t, classicInput)
	eng, _ := NewEngine(an, "lr1")
	tr := eng.Run([]string{"a", "z", "d"}, validSet(classicInput.Terminals))
	if tr.Status != "error" {
		t.Fatalf("undeclared token must be an error, got %s", tr.Status)
	}
}

func validSet(terms []string) map[string]bool {
	m := map[string]bool{}
	for _, x := range terms {
		m[x] = true
	}
	return m
}
