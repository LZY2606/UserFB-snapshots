package lr

import (
	"strings"
	"testing"
)

// Grammar from materials/grammar.json: canonical LR(1) conflict free
// but LALR merge introduces reduce/reduce conflicts on d and e.
func counterexampleGrammar() *Grammar {
	return &Grammar{
		Terminals:    []string{"a", "b", "c", "d", "e"},
		Nonterminals: []string{"S", "A", "B"},
		Start:        "S",
		Rules: []Rule{
			{ID: "s1", LHS: "S", Rhs: []string{"a", "A", "d"}},
			{ID: "s2", LHS: "S", Rhs: []string{"b", "A", "e"}},
			{ID: "s3", LHS: "S", Rhs: []string{"a", "B", "e"}},
			{ID: "s4", LHS: "S", Rhs: []string{"b", "B", "d"}},
			{ID: "a1", LHS: "A", Rhs: []string{"c"}},
			{ID: "b1", LHS: "B", Rhs: []string{"c"}},
		},
	}
}

func TestCanonicalCleanLALRConflicts(t *testing.T) {
	res, err := Build(counterexampleGrammar())
	if err != nil || !res.OK {
		t.Fatalf("build failed: %v %s", err, res.Error)
	}
	if res.CanonicalTable.HasConflicts {
		t.Fatalf("canonical LR(1) must be conflict free, got %v", res.CanonicalTable.Conflicts)
	}
	if !res.LALRTable.HasConflicts {
		t.Fatal("LALR table must contain merge-introduced conflicts")
	}
	if got := res.LALRTable.ReduceReduceCount; got != 2 {
		t.Fatalf("want 2 reduce/reduce conflicts, got %d", got)
	}
	if got := res.LALRTable.MergeOnlyCount; got != 2 {
		t.Fatalf("want all 2 conflicts merge-only, got %d", got)
	}
	syms := map[string]bool{}
	for _, c := range res.LALRTable.Conflicts {
		syms[c.Symbol] = true
		if c.Inherent || !c.MergeIntroduced {
			t.Fatalf("conflict on %s must be classified merge-introduced", c.Symbol)
		}
	}
	if !syms["d"] || !syms["e"] {
		t.Fatalf("conflicts expected on d and e, got %v", syms)
	}
	// Fewer LALR states than canonical states proves merging happened.
	if len(res.LALRStates) >= len(res.CanonicalStates) {
		t.Fatalf("expected fewer merged states: canon=%d lalr=%d",
			len(res.CanonicalStates), len(res.LALRStates))
	}
}

func TestLookaheadProvenance(t *testing.T) {
	res, _ := Build(counterexampleGrammar())
	// Every LALR item lookahead must trace to at least one canonical
	// state; every merged state must name its canonical members.
	for _, st := range res.LALRStates {
		if len(st.CanonicalStates) == 0 {
			t.Fatalf("merged state %d has no canonical members", st.ID)
		}
		for _, it := range st.Items {
			for _, lo := range it.Lookaheads {
				if len(lo.Origins) == 0 {
					t.Fatalf("lookahead %s has no origin in L%d", lo.Lookahead, st.ID)
				}
				for _, o := range lo.Origins {
					if o.StateID < 0 || o.StateID >= len(res.CanonicalStates) {
						t.Fatalf("origin state id out of range: %d", o.StateID)
					}
				}
			}
		}
	}
	// Item-level provenance: in the merged core, one item's lookahead
	// union must aggregate contributions from multiple canonical
	// states (that union is exactly what makes the conflict appear).
	foundMultiOrigin := false
	for _, st := range res.LALRStates {
		for _, it := range st.Items {
			states := map[int]bool{}
			for _, lo := range it.Lookaheads {
				for _, o := range lo.Origins {
					states[o.StateID] = true
				}
			}
			if len(states) > 1 {
				foundMultiOrigin = true
			}
		}
	}
	if !foundMultiOrigin {
		t.Fatal("expected a merged item whose lookaheads span multiple canonical states")
	}
}

func TestAmbiguousGrammarInherentConflict(t *testing.T) {
	g := &Grammar{
		Terminals:    []string{"+", "id"},
		Nonterminals: []string{"E"},
		Start:        "E",
		Rules: []Rule{
			{ID: "e1", LHS: "E", Rhs: []string{"E", "+", "E"}},
			{ID: "e2", LHS: "E", Rhs: []string{"id"}},
		},
	}
	res, _ := Build(g)
	if !res.OK {
		t.Fatalf("build error: %s", res.Error)
	}
	if len(res.CanonicalTable.Conflicts) == 0 {
		t.Fatal("ambiguous grammar must already conflict in canonical LR(1)")
	}
	var sawSR bool
	for _, c := range res.CanonicalTable.Conflicts {
		if c.Type != "shift-reduce" || !c.Inherent {
			t.Fatalf("canonical conflict must be inherent shift/reduce, got %+v", c)
		}
		sawSR = true
	}
	if !sawSR {
		t.Fatal("no shift/reduce conflict found")
	}
	// The same pair must not be re-labelled merge-introduced in LALR.
	for _, c := range res.LALRTable.Conflicts {
		if c.Type == "shift-reduce" && c.MergeIntroduced {
			t.Fatalf("inherent shift/reduce pair mislabelled as merge-only: %+v", c)
		}
	}
}

func TestEpsilonNullableLeftRecursion(t *testing.T) {
	g := &Grammar{
		Terminals:    []string{"a"},
		Nonterminals: []string{"S", "A"},
		Start:        "S",
		Rules: []Rule{
			{ID: "r1", LHS: "S", Rhs: []string{"S", "a"}}, // left recursive
			{ID: "r2", LHS: "S", Rhs: []string{"A"}},      // indirectly nullable
			{ID: "r3", LHS: "A", Rhs: []string{}},         // epsilon
		},
	}
	gi, err := g.prepare()
	if err != nil {
		t.Fatal(err)
	}
	if !gi.nullable["A"] || !gi.nullable["S"] {
		t.Fatalf("both A and S must be nullable, got %v", gi.nullable)
	}
	res, _ := Build(g)
	if !res.OK {
		t.Fatalf("build error: %s", res.Error)
	}
	if res.Incomplete {
		t.Fatal("normal grammar must not hit the state limit")
	}
	// Empty input must be accepted on both tables.
	for _, which := range []string{"canonical", "lalr"} {
		pr, perr := Parse(&ParseRequest{Grammar: *g, Tokens: nil, WhichTable: which})
		if perr != nil || !pr.OK {
			t.Fatalf("parse %s failed: %v %s", which, perr, pr.Error)
		}
		if pr.Status != "accepted" {
			t.Fatalf("empty input must be accepted on %s table, status=%s", which, pr.Status)
		}
	}
	// Non-empty input on the left-recursive grammar also accepts.
	pr, _ := Parse(&ParseRequest{Grammar: *g, Tokens: []string{"a", "a"}, WhichTable: "canonical"})
	if pr.Status != "accepted" {
		t.Fatalf("a a should accept, got %s", pr.Status)
	}
}

func TestConflictStopsAndDecisionResumes(t *testing.T) {
	g := &Grammar{
		Terminals:    []string{"+", "id"},
		Nonterminals: []string{"E"},
		Start:        "E",
		Rules: []Rule{
			{ID: "e1", LHS: "E", Rhs: []string{"E", "+", "E"}},
			{ID: "e2", LHS: "E", Rhs: []string{"id"}},
		},
	}
	// Without a decision the parse must stop at the conflict cell,
	// never silently choosing the first candidate.
	pr, _ := Parse(&ParseRequest{
		Grammar: *g, Tokens: []string{"id", "+", "id", "+", "id"}, WhichTable: "canonical",
	})
	if pr.Status != "conflict" || pr.ConflictCell == nil {
		t.Fatalf("expected conflict stop, got status=%s", pr.Status)
	}
	if len(pr.ConflictCell.Candidates) < 2 {
		t.Fatal("conflict cell must expose all candidates")
	}
	// Pick the shift candidate via its identity and resume.
	shift := pr.ConflictCell.Candidates[0]
	for _, cand := range pr.ConflictCell.Candidates {
		if cand.Kind == "shift" {
			shift = cand
		}
	}
	pr2, _ := Parse(&ParseRequest{
		Grammar:    *g,
		Tokens:     []string{"id", "+", "id", "+", "id"},
		WhichTable: "canonical",
		Decisions: []ParseDecision{{
			StateFingerprint: pr.ConflictCell.Fingerprint,
			Symbol:           pr.ConflictCell.Symbol,
			ActionIdentity:   shift.Identity,
		}},
	})
	if pr2.Status != "accepted" {
		t.Fatalf("shift decision should let the parse accept, got %s: %+v", pr2.Status, pr2.Steps)
	}
	if len(pr2.UsedDecisions) == 0 {
		t.Fatal("applied decision must be reported back")
	}
}

func TestIdentitySurvivesStateRenumbering(t *testing.T) {
	g1 := counterexampleGrammar()
	r1, _ := Build(g1)
	// Add an unrelated, reachable production so state numbering shifts.
	g2 := counterexampleGrammar()
	g2.Terminals = append(g2.Terminals, "z")
	g2.Rules = append(g2.Rules, Rule{ID: "z1", LHS: "S", Rhs: []string{"z", "A"}})
	r2, _ := Build(g2)
	if !r2.OK {
		t.Fatalf("extended grammar build error: %s", r2.Error)
	}
	fp1 := map[string]bool{}
	for _, s := range r1.CanonicalStates {
		fp1[s.Fingerprint] = true
	}
	fp2 := map[string]bool{}
	for _, s := range r2.CanonicalStates {
		fp2[s.Fingerprint] = true
	}
	// Unchanged item sets must keep an identical content fingerprint,
	// regardless of their new state number.
	common := 0
	for fp := range fp1 {
		if fp2[fp] {
			common++
		}
	}
	if common == 0 {
		t.Fatal("no state kept its content identity after the edit")
	}
	// The LALR core fingerprints used to persist conflict choices must
	// likewise remain valid keys in the edited grammar for unchanged
	// cores.
	core1 := map[string]bool{}
	for _, s := range r1.LALRStates {
		core1[s.Fingerprint] = true
	}
	coreHit := 0
	for _, s := range r2.LALRStates {
		if core1[s.Fingerprint] {
			coreHit++
		}
	}
	if coreHit == 0 {
		t.Fatal("no LALR core identity survived the edit; choices could not be restored by identity")
	}
}

func TestValidationRejectsEOFInRules(t *testing.T) {
	g := counterexampleGrammar()
	g.Rules[0].Rhs = append(g.Rules[0].Rhs, EOF)
	if err := g.Validate(); err == nil || !strings.Contains(err.Error(), "reserved") {
		t.Fatalf("expected reserved-symbol validation error, got %v", err)
	}
}

func TestIncompleteStateLimit(t *testing.T) {
	// Lower the cap in-package and confirm the result is explicitly
	// flagged incomplete rather than presented as a complete table.
	old := maxStates
	maxStates = 2
	defer func() { maxStates = old }()

	res, _ := Build(counterexampleGrammar())
	if !res.OK {
		t.Fatalf("build must still return a partial result, got error: %s", res.Error)
	}
	if !res.Incomplete {
		t.Fatal("construction past the cap must set incomplete=true")
	}
	if res.StateLimit != MaxStates {
		t.Fatalf("public limit must remain %d, got %d", MaxStates, res.StateLimit)
	}
	// Parsing an incomplete table must be refused.
	pr, _ := Parse(&ParseRequest{
		Grammar: *counterexampleGrammar(), Tokens: []string{"a", "c", "d"}, WhichTable: "canonical",
	})
	if pr.OK {
		t.Fatal("parse must refuse an incomplete table, not claim success")
	}
}
