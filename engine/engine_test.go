package engine

import (
	"testing"
)

func trapGrammarInput() *GrammarInput {
	return &GrammarInput{
		Terminals:    []string{"a", "b", "c", "d", "e"},
		Nonterminals: []string{"S", "A", "B"},
		Start:        "S",
		Rules: []RuleInput{
			{Raw: RawRule{ID: "s1", LHS: "S", RHS: []string{"a", "A", "d"}}},
			{Raw: RawRule{ID: "s2", LHS: "S", RHS: []string{"b", "A", "e"}}},
			{Raw: RawRule{ID: "s3", LHS: "S", RHS: []string{"a", "B", "e"}}},
			{Raw: RawRule{ID: "s4", LHS: "S", RHS: []string{"b", "B", "d"}}},
			{Raw: RawRule{ID: "a1", LHS: "A", RHS: []string{"c"}}},
			{Raw: RawRule{ID: "b1", LHS: "B", RHS: []string{"c"}}},
		},
	}
}

func dslGrammar(rules []string) *GrammarInput {
	in := &GrammarInput{}
	for _, r := range rules {
		in.Rules = append(in.Rules, RuleInput{DSL: r})
	}
	return in
}

// runSession drives a session until terminal status or a conflict requiring
// choice. choices maps cellKey -> chosen action key; when a conflict is hit
// and no choice is supplied it returns the view.
func drive(t *testing.T, br *BuildResult, mode string, tokens []string, choices map[string]string) SessionView {
	t.Helper()
	sess, err := NewSession(br, mode, tokens)
	if err != nil {
		t.Fatalf("NewSession: %v", err)
	}
	for i := 0; i < 500; i++ {
		v, err := sess.Step("")
		if err != nil {
			t.Fatalf("Step: %v", err)
		}
		if v.Status == StatusAwaitChoice {
			if choices == nil {
				return v
			}
			key := choices[v.Conflict.CellKey]
			if key == "" {
				t.Fatalf("no choice for cell %s candidates=%+v", v.Conflict.CellKey, v.Conflict.Candidates)
			}
			v, err = sess.Step(key)
			if err != nil {
				t.Fatalf("Step(choice): %v", err)
			}
		}
		if v.Status == StatusAccepted || v.Status == StatusError {
			return v
		}
	}
	t.Fatal("session did not terminate")
	return SessionView{}
}

func TestMergeTrapLR1CleanLALRNewRR(t *testing.T) {
	br, an, err := Build(trapGrammarInput(), []string{"a", "c", "d"}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	if an.Status != "complete" || an.Truncated {
		t.Fatalf("expected complete build, got %s truncated=%v notice=%s", an.Status, an.Truncated, an.Notice)
	}
	lr1 := an.LR1
	lalr := an.LALR
	t.Logf("LR1 states=%d SR=%d RR=%d ; LALR states=%d conflicts=%d mergeOnly=%d groups=%d",
		lr1.StateCount, len(lr1.SRConflicts), len(lr1.RRConflicts),
		lalr.StateCount, len(lalr.Conflicts), len(lalr.MergeOnly), len(lalr.MergeGroups))

	if len(lr1.SRConflicts) != 0 || len(lr1.RRConflicts) != 0 {
		t.Fatalf("trap grammar must be LR(1) conflict-free, got SR=%d RR=%d", len(lr1.SRConflicts), len(lr1.RRConflicts))
	}
	if lr1.StateCount != 14 {
		t.Errorf("LR1 state count = %d, want 14", lr1.StateCount)
	}
	if lalr.StateCount != 13 {
		t.Errorf("LALR state count = %d, want 13 (one core merge pair)", lalr.StateCount)
	}

	// Exactly one merge group with two LR(1) sources.
	var pairGroup *MergeGroup
	for i := range lalr.MergeGroups {
		g := &lalr.MergeGroups[i]
		if len(g.LR1IDs) == 2 {
			if pairGroup != nil {
				t.Fatalf("more than one merged group: %+v and %+v", pairGroup, g)
			}
			pairGroup = g
		}
	}
	if pairGroup == nil {
		t.Fatal("expected exactly one 2-state merge group")
	}
	t.Logf("merge group L%d <- LR1 %v key=%s", pairGroup.LALRID, pairGroup.LR1IDs, pairGroup.Key)

	// Merge-only conflicts: two RR pairs on d and e.
	if len(lalr.MergeOnly) != 2 {
		t.Fatalf("mergeOnly = %d, want 2: %+v", len(lalr.MergeOnly), lalr.MergeOnly)
	}
	terms := map[string]bool{}
	for _, cf := range lalr.MergeOnly {
		if cf.Kind != KindRR || cf.Classification != ClassMergeNew || !cf.MergeNew {
			t.Fatalf("unexpected merge-only conflict: %+v", cf)
		}
		if !(cf.Terminal == "d" || cf.Terminal == "e") {
			t.Fatalf("merge-only conflict on unexpected terminal %q", cf.Terminal)
		}
		if cf.ActionA.ProdID != "a1" && cf.ActionB.ProdID != "a1" {
			t.Fatalf("RR pair should involve a1/b1: %s vs %s", cf.ActionA.ProdID, cf.ActionB.ProdID)
		}
		terms[cf.Terminal] = true
		// Each source LR(1) cell must contain only one of the two reductions.
		if len(cf.Sources) != 2 {
			t.Fatalf("expected 2 source cells, got %d", len(cf.Sources))
		}
		for _, src := range cf.Sources {
			if len(src.Actions) != 1 {
				t.Errorf("source LR1 state I%d cell %s should have exactly 1 action, got %d", src.LR1StateID, cf.Terminal, len(src.Actions))
			}
			if !src.HasPair {
				// expected: pair never coexists in one original cell
			} else {
				t.Errorf("pair classified merge-new but source I%d reports HasPair", src.LR1StateID)
			}
		}
	}
	if !terms["d"] || !terms["e"] {
		t.Fatalf("expected merge RR on both d and e, got %v", terms)
	}

	// Table cross-check from the raw LR(1) tables: on d there are two distinct
	// single-reduce cells (a1 in one, b1 in the other).
	dReduceByState := map[int]string{}
	for sid, cells := range br.LR1.Action {
		for _, a := range cells["d"] {
			if a.Kind == ActReduce {
				dReduceByState[sid] = a.ProdID
			}
		}
	}
	if len(dReduceByState) != 2 {
		t.Fatalf("LR1 d reduce cells = %v, want two distinct states", dReduceByState)
	}
	ids := map[string]bool{}
	for _, pid := range dReduceByState {
		ids[pid] = true
	}
	if !ids["a1"] || !ids["b1"] {
		t.Fatalf("LR1 d cells must reduce a1 and b1 separately, got %v", dReduceByState)
	}

	// The merged LALR d cell keeps BOTH candidates.
	mCell := br.LALR.Action[pairGroup.LALRID]["d"]
	if len(mCell) != 2 {
		t.Fatalf("LALR merged d cell candidates = %d, want 2", len(mCell))
	}
	gotProds := map[string]bool{}
	for _, a := range mCell {
		gotProds[a.ProdID] = true
	}
	if !gotProds["a1"] || !gotProds["b1"] {
		t.Fatalf("merged d cell must contain a1+b1, got %v", gotProds)
	}

	// Provenance: merged a1 item's d lookahead traces to an original LR1 state.
	var foundProv bool
	for _, st := range lalr.States {
		for _, it := range st.Items {
			if it.ProdID == "a1" {
				for _, p := range it.Provenance {
					if p.LA == "d" && len(p.Sources) > 0 {
						foundProv = true
						for _, s := range p.Sources {
							t.Logf("provenance a1[ d ] <- %s item %s dot=%d", s.Label, s.ProdID, s.Dot)
						}
					}
				}
			}
		}
	}
	if !foundProv {
		t.Fatal("merged lookahead d for a1 has no LR(1) provenance")
	}
}

func TestCounterexampleOriginalSRNotMerge(t *testing.T) {
	in := dslGrammar([]string{"E->E + E", "E->id"})
	br, an, err := Build(in, []string{"id", "+", "id", "+", "id"}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	lr1 := an.LR1
	lalr := an.LALR
	t.Logf("counterexample LR1 SR=%d RR=%d ; LALR conflicts=%d mergeOnly=%d groups=%d",
		len(lr1.SRConflicts), len(lr1.RRConflicts), len(lalr.Conflicts), len(lalr.MergeOnly), len(lalr.MergeGroups))

	if len(lr1.SRConflicts) == 0 {
		t.Fatal("E->E+E must have an original LR(1) shift/reduce conflict on +")
	}
	foundSR := false
	for _, cf := range lr1.SRConflicts {
		if cf.Terminal == "+" && (cf.ActionA.ProdID == "r0" || cf.ActionB.ProdID == "r0") {
			foundSR = true
			t.Logf("LR1 original SR at %s: %s vs %s", cf.CellKey, cf.ActionA.Label, cf.ActionB.Label)
		}
	}
	if !foundSR {
		t.Fatal("expected LR1 SR conflict involving E->E+E on +")
	}
	if len(lalr.MergeOnly) != 0 {
		t.Fatalf("counterexample must not produce merge-new pairs, got %+v", lalr.MergeOnly)
	}
	// The same SR pair in LALR must be classified original via its source cell.
	var lalrSROriginal bool
	for _, cf := range lalr.Conflicts {
		if cf.Kind == KindSR && cf.Terminal == "+" && cf.Classification == ClassOriginal {
			lalrSROriginal = true
			var pairCoexists bool
			for _, src := range cf.Sources {
				if src.HasPair {
					pairCoexists = true
				}
			}
			if !pairCoexists {
				t.Errorf("original-classified LALR pair has no source cell containing both actions")
			}
		}
	}
	if !lalrSROriginal {
		t.Fatal("LALR SR pair on + must be classified original")
	}

	// Replay in LR1 mode stops at the conflict cell with two candidates.
	v := drive(t, br, "lr1", []string{"id", "+", "id", "+", "id"}, nil)
	if v.Status != StatusAwaitChoice {
		t.Fatalf("LR1 replay should stop at conflict, status=%s last=%+v", v.Status, v.LastStep)
	}
	if v.Conflict == nil || len(v.Conflict.Candidates) != 2 {
		t.Fatalf("conflict payload candidates = %+v", v.Conflict)
	}
	var hasShift, hasReduce bool
	for _, a := range v.Conflict.Candidates {
		if a.Kind == ActShift {
			hasShift = true
		}
		if a.Kind == ActReduce && a.ProdID == "r0" {
			hasReduce = true
		}
	}
	if !hasShift || !hasReduce {
		t.Fatalf("conflict cell must offer shift and reduce r0, got %+v", v.Conflict.Candidates)
	}
	// Choosing the reduce (left-assoc) path must still accept.
	v2 := drive(t, br, "lr1", []string{"id", "+", "id", "+", "id"},
		map[string]string{v.Conflict.CellKey: "reduce|r0"})
	if v2.Status != StatusAccepted {
		t.Fatalf("reduce choice should accept, got status=%s last=%+v", v2.Status, v2.LastStep)
	}
}

func TestRecoveryEpsilonAndConvergence(t *testing.T) {
	in := dslGrammar([]string{"S->A", "A->a A", "A->epsilon"})
	br, an, err := Build(in, []string{}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	if an.Truncated {
		t.Fatal("recovery grammar must not hit state cap")
	}
	if len(an.LR1.SRConflicts)+len(an.LR1.RRConflicts) != 0 {
		t.Fatalf("recovery grammar should be conflict-free: %+v", an.LR1.Conflicts)
	}
	// Epsilon item A -> ·ε with EOF lookahead must exist in I0.
	i0 := an.LR1.States[0]
	var epsItem *ItemView
	for i := range i0.Items {
		if i0.Items[i].ProdID == "r2" {
			epsItem = &i0.Items[i]
		}
	}
	if epsItem == nil || !epsItem.Epsilon || !epsItem.Complete {
		t.Fatalf("missing complete epsilon item in I0: %+v", i0.Items)
	}
	if len(epsItem.Lookaheads) != 1 || epsItem.Lookaheads[0] != EOF {
		t.Fatalf("epsilon item lookaheads = %v, want [$]", epsItem.Lookaheads)
	}

	// Empty input must accept with a zero-pop epsilon reduction.
	v := drive(t, br, "lalr", []string{}, nil)
	if v.Status != StatusAccepted {
		t.Fatalf("empty input should accept, status=%s last=%+v", v.Status, v.LastStep)
	}
	var sawEpsReduce bool
	for _, st := range v.Steps {
		if st.Kind == StepReduce && st.Action != nil && st.Action.ProdID == "r2" {
			sawEpsReduce = true
			if st.PopCount != 0 {
				t.Errorf("epsilon reduction popCount=%d want 0", st.PopCount)
			}
		}
	}
	if !sawEpsReduce {
		t.Fatalf("replay did not reduce A->epsilon: %+v", v.Steps)
	}

	// Determinism: rebuilding yields identical state identities/order.
	_, an2, err := Build(in, []string{}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	if len(an2.LR1.States) != len(an.LR1.States) {
		t.Fatalf("rebuild state count differs: %d vs %d", len(an2.LR1.States), len(an.LR1.States))
	}
	for i := range an.LR1.States {
		if an.LR1.States[i].Key != an2.LR1.States[i].Key {
			t.Fatalf("state %d identity differs across rebuild", i)
		}
	}
	// Non-empty recursive input also parses.
	v2 := drive(t, br, "lalr", []string{"a", "a"}, nil)
	if v2.Status != StatusAccepted {
		t.Fatalf("[a,a] should accept via A->aA recursion, status=%s %+v", v2.Status, v2.LastStep)
	}
}

func TestNullableChainAndCleanLeftRec(t *testing.T) {
	in := &GrammarInput{
		Terminals:    []string{"a", "b", "c"},
		Nonterminals: []string{"S", "A", "B", "C"},
		Start:        "S",
		Rules: []RuleInput{
			{Raw: RawRule{ID: "n-s", LHS: "S", RHS: []string{"A", "B"}}},
			{Raw: RawRule{ID: "n-a1", LHS: "A", RHS: []string{"a"}}},
			{Raw: RawRule{ID: "n-a2", LHS: "A", RHS: []string{}}},
			{Raw: RawRule{ID: "n-b", LHS: "B", RHS: []string{"C"}}},
			{Raw: RawRule{ID: "n-c1", LHS: "C", RHS: []string{}}},
			{Raw: RawRule{ID: "n-c2", LHS: "C", RHS: []string{"c"}}},
		},
	}
	br, _, err := Build(in, nil, 2000)
	if err != nil {
		t.Fatal(err)
	}
	for _, toks := range [][]string{{}, {"a", "c"}, {"c"}, {"a"}} {
		v := drive(t, br, "lalr", toks, nil)
		if v.Status != StatusAccepted {
			t.Errorf("nullable chain tokens %v should accept, got %s (%s)", toks, v.Status, lastMsg(v))
		}
	}

	clean := &GrammarInput{
		Terminals:    []string{"+", "id"},
		Nonterminals: []string{"E"},
		Start:        "E",
		Rules: []RuleInput{
			{Raw: RawRule{ID: "l-add", LHS: "E", RHS: []string{"E", "+", "id"}}},
			{Raw: RawRule{ID: "l-id", LHS: "E", RHS: []string{"id"}}},
		},
	}
	br2, an2, err := Build(clean, []string{"id", "+", "id", "+", "id"}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	if len(an2.LR1.Conflicts) != 0 || len(an2.LALR.Conflicts) != 0 {
		t.Fatalf("clean left-recursive grammar must be conflict-free: lr1=%d lalr=%d",
			len(an2.LR1.Conflicts), len(an2.LALR.Conflicts))
	}
	v := drive(t, br2, "lalr", []string{"id", "+", "id", "+", "id"}, nil)
	if v.Status != StatusAccepted {
		t.Fatalf("clean left-rec parse should accept: %s %s", v.Status, lastMsg(v))
	}
}

func TestTrapReplayChoicePaths(t *testing.T) {
	br, _, err := Build(trapGrammarInput(), []string{"a", "c", "d"}, 2000)
	if err != nil {
		t.Fatal(err)
	}
	// LR1 mode is conflict-free and accepts a c d.
	vLR1 := drive(t, br, "lr1", []string{"a", "c", "d"}, nil)
	if vLR1.Status != StatusAccepted {
		t.Fatalf("LR1 replay a c d should accept: %s %s", vLR1.Status, lastMsg(vLR1))
	}

	// LALR stops at the merged d cell. Choosing the context-correct A->c
	// (a c d = a A d) accepts.
	v := drive(t, br, "lalr", []string{"a", "c", "d"}, nil)
	if v.Status != StatusAwaitChoice || v.Conflict == nil {
		t.Fatalf("LALR replay should pause at merge cell: status=%s", v.Status)
	}
	if v.Conflict.Terminal != "d" {
		t.Fatalf("conflict terminal = %q want d", v.Conflict.Terminal)
	}
	keyA := "reduce|a1"
	keyB := "reduce|b1"
	var hasA, hasB bool
	for _, a := range v.Conflict.Candidates {
		if a.Key == keyA {
			hasA = true
		}
		if a.Key == keyB {
			hasB = true
		}
	}
	if !hasA || !hasB {
		t.Fatalf("candidates must offer both reductions: %+v", v.Conflict.Candidates)
	}
	vOK := drive(t, br, "lalr", []string{"a", "c", "d"}, map[string]string{v.Conflict.CellKey: keyA})
	if vOK.Status != StatusAccepted {
		t.Fatalf("choosing A->c on a c d should accept, got %s (%s)", vOK.Status, lastMsg(vOK))
	}
	// Choosing B->c in the a...d context leads to the a B e expectation and
	// fails on d rather than silently succeeding.
	vBad := drive(t, br, "lalr", []string{"a", "c", "d"}, map[string]string{v.Conflict.CellKey: keyB})
	if vBad.Status != StatusError {
		t.Fatalf("wrong candidate should reach an error, got status=%s", vBad.Status)
	}
	t.Logf("wrong-choice path message: %s", lastMsg(vBad))

	// Other strings pin the cross pairing: a c e needs B; b c d needs B; b c e needs A.
	cases := []struct {
		tokens []string
		choose string
		accept bool
	}{
		{[]string{"a", "c", "e"}, keyB, true},
		{[]string{"b", "c", "d"}, keyB, true},
		{[]string{"b", "c", "e"}, keyA, true},
		{[]string{"a", "c", "e"}, keyA, false},
	}
	for _, tc := range cases {
		paused := drive(t, br, "lalr", tc.tokens, nil)
		if paused.Status != StatusAwaitChoice {
			t.Fatalf("%v expected conflict pause, got %s", tc.tokens, paused.Status)
		}
		res := drive(t, br, "lalr", tc.tokens, map[string]string{paused.Conflict.CellKey: tc.choose})
		if (res.Status == StatusAccepted) != tc.accept {
			t.Errorf("%v choose %s: accept=%v want %v (status=%s msg=%s)",
				tc.tokens, tc.choose, res.Status == StatusAccepted, tc.accept, res.Status, lastMsg(res))
		}
	}
}

func TestStateCapReturnsIncomplete(t *testing.T) {
	br, an, err := Build(trapGrammarInput(), nil, 3)
	if err != nil {
		t.Fatal(err)
	}
	if !an.Truncated || an.Status != "incomplete" {
		t.Fatalf("cap=3 should mark incomplete, got status=%s truncated=%v", an.Status, an.Truncated)
	}
	if an.LR1.StateCount > 3 {
		t.Fatalf("LR1 states=%d exceeds cap 3", an.LR1.StateCount)
	}
	if an.Notice == "" {
		t.Fatal("incomplete build must carry an explanatory notice")
	}
	if br.LALR == nil || len(an.LALR.States) == 0 {
		t.Fatal("partial completed part (LALR) should still be returned")
	}
}

func TestCellIdentityStableWhenStateNumbersShift(t *testing.T) {
	v1 := trapGrammarInput()
	_, an1, err := Build(v1, nil, 2000)
	if err != nil {
		t.Fatal(err)
	}
	key1 := an1.LALR.MergeOnly[0].CellKey
	var sid1 int
	for _, cf := range an1.LALR.MergeOnly {
		if cf.CellKey == key1 {
			sid1 = cf.StateID
		}
	}
	// Edit grammar: add a reachable new S alternative "S -> z" with a fresh
	// terminal. Its early state is discovered before the c-merge group, so
	// numeric state ids shift; the item-set identity key must stay the same.
	v2 := trapGrammarInput()
	v2.Rules = append(v2.Rules, RuleInput{Raw: RawRule{ID: "zz0", LHS: "S", RHS: []string{"z"}}})
	v2.Terminals = append(v2.Terminals, "z")
	_, an2, err := Build(v2, nil, 2000)
	if err != nil {
		t.Fatal(err)
	}
	var found bool
	var sid2 int
	for _, cf := range an2.LALR.MergeOnly {
		if cf.CellKey == key1 {
			found = true
			sid2 = cf.StateID
		}
	}
	if !found {
		t.Fatalf("cell identity %s not recoverable after grammar edit", key1)
	}
	t.Logf("merged cell numeric state id v1=L%d v2=L%d (identity key stable)", sid1, sid2)
	if sid1 == sid2 {
		t.Log("note: numeric id happened not to shift for this edit; identity lookup is the contract")
	}
	// A substantive edit to the A->c production changes its kernel item
	// (dot position / rhs), so the old cell identity must not be rebound.
	v3 := trapGrammarInput()
	v3.Rules[4] = RuleInput{Raw: RawRule{ID: "a1", LHS: "A", RHS: []string{"c", "x"}}}
	v3.Terminals = append(v3.Terminals, "x")
	_, an3, err := Build(v3, nil, 2000)
	if err != nil {
		t.Fatal(err)
	}
	for _, cf := range an3.LALR.MergeOnly {
		if cf.CellKey == key1 {
			t.Fatal("old cell identity unexpectedly present after the production changed")
		}
	}
}

func lastMsg(v SessionView) string {
	if v.LastStep != nil {
		return v.LastStep.Message
	}
	return ""
}
