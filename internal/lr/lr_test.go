package lr

import (
	"testing"

	"lralr/internal/grammar"
)

func build(t *testing.T, in grammar.Input) *Analysis {
	t.Helper()
	g, err := grammar.Build(in)
	if err != nil {
		t.Fatal(err)
	}
	an, err := Build(g)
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

func TestClassicMergeConflict(t *testing.T) {
	an := build(t, classicInput)
	if an.Incomplete {
		t.Fatal("normal sample must not hit the state limit")
	}
	if len(an.Canonical.Conflicts) != 0 {
		t.Fatalf("canonical LR(1) must be conflict-free, got %d", len(an.Canonical.Conflicts))
	}
	if len(an.Canonical.States) != 14 {
		t.Errorf("expected 14 canonical states, got %d", len(an.Canonical.States))
	}
	if len(an.LALR.States) != 13 {
		t.Errorf("expected 13 LALR states, got %d", len(an.LALR.States))
	}
	if an.LALR.Counts.MergeReduceReduce != 2 {
		t.Errorf("expected 2 merge reduce/reduce conflicts, got %+v", an.LALR.Counts)
	}
	for _, cf := range an.LALR.Conflicts {
		if cf.Scope != "merge" || cf.Type != "reduce-reduce" {
			t.Errorf("unexpected conflict: %+v", cf)
		}
		if len(cf.SharedStates) != 0 {
			t.Errorf("merge conflict must have disjoint contributors: %+v", cf)
		}
	}
	// The merged state must trace each lookahead back to both LR(1) states.
	merged := an.LALR.States[6]
	if len(merged.CanonicalIDs) != 2 {
		t.Fatalf("state 6 should merge two LR(1) states, got %v", merged.CanonicalIDs)
	}
	originCount := map[string]int{}
	for _, it := range merged.Items {
		for _, o := range it.Origins {
			originCount[o.Terminal] += len(o.States)
		}
	}
	if originCount["d"] != 2 || originCount["e"] != 2 {
		t.Errorf("lookahead origins not traced back to source states: %v", originCount)
	}
}

func TestCanonicalConflictStaysCanonicalAfterMerge(t *testing.T) {
	an := build(t, grammar.Input{
		Terminals:    []string{"+", "id"},
		Nonterminals: []string{"E"},
		Start:        "E",
		Rules: []grammar.Rule{
			{ID: "e1", LHS: "E", Rhs: []string{"E", "+", "E"}},
			{ID: "e2", LHS: "E", Rhs: []string{"id"}},
		},
	})
	if len(an.Canonical.Conflicts) != 1 {
		t.Fatalf("expected one canonical conflict, got %d", len(an.Canonical.Conflicts))
	}
	cf := an.Canonical.Conflicts[0]
	if cf.Scope != "canonical" || cf.Type != "shift-reduce" || len(cf.SharedStates) == 0 {
		t.Fatalf("ambiguity must be classified as canonical shift-reduce: %+v", cf)
	}
	lalrCF := an.LALR.Conflicts[0]
	if lalrCF.Scope != "canonical" {
		t.Fatalf("merge must not relabel a pre-existing conflict: %+v", lalrCF)
	}
}

func TestEpsilonAndDeterministicStates(t *testing.T) {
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
	first := build(t, in)
	second := build(t, in)
	if len(first.Canonical.States) != len(second.Canonical.States) {
		t.Fatal("rebuild changed state count")
	}
	for i := range first.Canonical.States {
		if first.Canonical.States[i].Sig != second.Canonical.States[i].Sig {
			t.Fatalf("state %d identity not stable across rebuilds", i)
		}
	}
	if len(first.Canonical.Conflicts) != 0 || len(first.LALR.Conflicts) != 0 {
		t.Fatal("epsilon grammar must be conflict-free")
	}
	if len(first.Canonical.States) != len(first.LALR.States) {
		t.Fatal("no LR(0) cores should merge for this grammar")
	}
}

func TestStateLimit(t *testing.T) {
	const n = 2500
	rules := make([]grammar.Rule, 0, n)
	nts := make([]string, 0, n)
	for i := 0; i < n; i++ {
		nts = append(nts, "A"+itoa(i))
	}
	for i := 0; i < n-1; i++ {
		rules = append(rules, grammar.Rule{ID: "r" + itoa(i), LHS: "A" + itoa(i), Rhs: []string{"a", "A" + itoa(i+1)}})
	}
	rules = append(rules, grammar.Rule{ID: "rend", LHS: "A" + itoa(n-1), Rhs: []string{"b"}})
	an := build(t, grammar.Input{
		Terminals: []string{"a", "b"}, Nonterminals: nts, Start: "A0", Rules: rules,
	})
	if !an.Incomplete || an.Warning == "" {
		t.Fatal("construction beyond the limit must be reported as incomplete")
	}
	if len(an.Canonical.States) > StateLimit {
		t.Fatalf("state limit violated: %d", len(an.Canonical.States))
	}
}

func TestConflictClassificationByContributorIntersection(t *testing.T) {
	// Two actions meeting only through disjoint contributor sets must be
	// classified as merge-introduced, for both shift/reduce and reduce/reduce.
	sr := classifyConflicts([]Action{
		{Kind: "shift", State: 7, Contributors: []int{3}},
		{Kind: "reduce", RuleID: "r1", Contributors: []int{8}},
	}, 2, "=")
	if len(sr) != 1 || sr[0].Type != "shift-reduce" || sr[0].Scope != "merge" {
		t.Fatalf("merge shift-reduce misclassified: %+v", sr)
	}
	if len(sr[0].SharedStates) != 0 || sr[0].State != 2 || sr[0].Lookahead != "=" {
		t.Fatalf("conflict metadata wrong: %+v", sr[0])
	}

	// The same pair inside one shared LR(1) state is inherently ambiguous.
	canonical := classifyConflicts([]Action{
		{Kind: "shift", State: 7, Contributors: []int{4, 9}},
		{Kind: "reduce", RuleID: "r1", Contributors: []int{4}},
	}, 4, "+")
	if len(canonical) != 1 || canonical[0].Scope != "canonical" ||
		len(canonical[0].SharedStates) != 1 || canonical[0].SharedStates[0] != 4 {
		t.Fatalf("canonical conflict misclassified: %+v", canonical)
	}

	// Identical reduce actions contributed by different states are not a conflict.
	same := classifyConflicts([]Action{
		{Kind: "reduce", RuleID: "r1", Contributors: []int{1}},
		{Kind: "reduce", RuleID: "r1", Contributors: []int{2}},
	}, 0, "x")
	if len(same) != 0 {
		t.Fatalf("same reduce from two contributors must not conflict: %+v", same)
	}

	// Distinct reduces with disjoint contributors: merge reduce/reduce.
	rr := classifyConflicts([]Action{
		{Kind: "reduce", RuleID: "r1", Contributors: []int{6}},
		{Kind: "reduce", RuleID: "r2", Contributors: []int{9}},
	}, 6, "d")
	if len(rr) != 1 || rr[0].Type != "reduce-reduce" || rr[0].Scope != "merge" {
		t.Fatalf("merge reduce-reduce misclassified: %+v", rr)
	}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var b []byte
	for i > 0 {
		b = append([]byte{byte('0' + i%10)}, b...)
		i /= 10
	}
	return string(b)
}
