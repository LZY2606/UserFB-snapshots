package regressloc

import (
	"reflect"
	"testing"
)

func mustGraph(t *testing.T, parents map[string][]string) *Graph {
	t.Helper()
	g, err := NewGraph(parents)
	if err != nil {
		t.Fatalf("NewGraph: %v", err)
	}
	return g
}

func mustFacts(t *testing.T, g *Graph, good, bad, skipped []string) *Facts {
	t.Helper()
	f, err := NewFacts(g, good, bad, skipped)
	if err != nil {
		t.Fatalf("NewFacts: %v", err)
	}
	return f
}

func TestNormalCase(t *testing.T) {
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}})
	f := mustFacts(t, g, []string{"r"}, []string{"z"}, nil)
	a := Analyze(g, f)
	if !a.Consistent {
		t.Fatalf("expected consistent, got conflict %+v", a.Conflict)
	}
	if want := []string{"a", "b", "z"}; !reflect.DeepEqual(a.Candidates, want) {
		t.Fatalf("candidates = %v, want %v", a.Candidates, want)
	}
	if a.Recommendation == nil || a.Recommendation.Node != "a" {
		t.Fatalf("recommendation = %+v, want a", a.Recommendation)
	}
	if a.Recommendation.WorstSize != 2 || a.Recommendation.SumSize != 3 {
		t.Fatalf("worst/sum = %d/%d, want 2/3", a.Recommendation.WorstSize, a.Recommendation.SumSize)
	}
	if want := []string{"b", "z"}; !reflect.DeepEqual(a.Recommendation.Pass.Candidates, want) {
		t.Fatalf("pass branch = %v, want %v", a.Recommendation.Pass.Candidates, want)
	}
	if want := []string{"a"}; !reflect.DeepEqual(a.Recommendation.Fail.Candidates, want) {
		t.Fatalf("fail branch = %v, want %v", a.Recommendation.Fail.Candidates, want)
	}
}

func TestTieBreaksByID(t *testing.T) {
	// Testing a and b has the same worst=2, sum=3, so the smaller ID wins.
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}})
	f := mustFacts(t, g, []string{"r"}, []string{"z"}, nil)
	a := Analyze(g, f)
	got := a.Recommendation.Node
	if got != "a" {
		t.Fatalf("tie break = %q, want a", got)
	}
}

func TestCounterexampleHasTwoConfirmed(t *testing.T) {
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "b": {"r"}, "z": {"a", "b"}})
	f := mustFacts(t, g, []string{"r"}, []string{"a", "b", "z"}, nil)
	a := Analyze(g, f)
	if !a.Consistent {
		t.Fatalf("expected consistent, conflict %+v", a.Conflict)
	}
	if want := []string{"a", "b"}; !reflect.DeepEqual(a.Candidates, want) {
		t.Fatalf("candidates = %v, want %v", a.Candidates, want)
	}
	if want := []string{"a", "b"}; !reflect.DeepEqual(a.Confirmed, want) {
		t.Fatalf("confirmed = %v, want %v", a.Confirmed, want)
	}
	if a.Recommendation != nil {
		t.Fatalf("must not force a single culprit, got %+v", a.Recommendation)
	}
	if a.Unique {
		t.Fatalf("two candidates cannot be unique")
	}
	if a.Eligible == nil || len(a.Eligible) != 0 {
		t.Fatalf("eligible = %v, want empty", a.Eligible)
	}
}

func TestRecoveryConflict(t *testing.T) {
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "z": {"a"}})
	f := mustFacts(t, g, []string{"z"}, []string{"a"}, nil)
	a := Analyze(g, f)
	if a.Consistent {
		t.Fatalf("expected conflict")
	}
	if a.Conflict == nil {
		t.Fatalf("missing conflict details")
	}
	if want := []string{"a", "z"}; !reflect.DeepEqual(a.Conflict.Path, want) {
		t.Fatalf("path = %v, want %v", a.Conflict.Path, want)
	}
	if a.Recommendation != nil {
		t.Fatalf("conflict must not recommend a test")
	}
}

func TestSkipKeepsUnknownAndCancelIsNoSkip(t *testing.T) {
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}})
	f := mustFacts(t, g, []string{"r"}, []string{"z"}, nil)
	a := Analyze(g, f)
	if a.Recommendation == nil || a.Recommendation.Node != "a" {
		t.Fatalf("expected recommendation a")
	}
	sess, err := NewSession(g.Parents, []string{"r"}, []string{"z"}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if err := sess.Apply(EventSkip, "a", Unknown, ""); err != nil {
		t.Fatal(err)
	}
	fa := Analyze(mustGraph(t, sess.Graph), sess.Facts)
	if len(fa.Candidates) != 3 || !reflect.DeepEqual(fa.Candidates, []string{"a", "b", "z"}) {
		t.Fatalf("skip must not remove candidates, got %v", fa.Candidates)
	}
	for _, id := range fa.Eligible {
		if id == "a" {
			t.Fatalf("skipped node must not be eligible")
		}
	}
	if rec := fa.Recommendation; rec == nil || rec.Node != "b" {
		t.Fatalf("after skipping a, recommendation = %+v, want b", rec)
	}
	// Cancelling a test records no verdict and no skip.
	if err := sess.Apply(EventCancel, "b", Unknown, "cancelled"); err != nil {
		t.Fatal(err)
	}
	if sess.Facts.Verdicts["b"] != Unknown || sess.Facts.Skipped["b"] {
		t.Fatalf("cancel changed facts")
	}
}

func TestInfeasibleBranchCountsZero(t *testing.T) {
	// r good, z bad, a on the path. Failing a is consistent; passing a is too.
	// v is an undeclared leaf child of z? Build a branch where failing a
	// contradicts a known passing descendant.
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "c": {"a"}, "z": {"c"}})
	f := mustFacts(t, g, []string{"c"}, []string{"z"}, nil)
	a := Analyze(g, f)
	if !a.Consistent {
		t.Fatalf("unexpected conflict: %+v", a.Conflict)
	}
	opt := findOption(t, a, "a")
	if opt.Fail.Feasible || opt.Fail.Count != 0 {
		t.Fatalf("failing a should be infeasible with count 0, got %+v", opt.Fail)
	}
	if opt.Fail.Conflict == nil {
		t.Fatalf("infeasible branch should carry the contradiction path")
	}
	if want := []string{"a", "c"}; !reflect.DeepEqual(opt.Fail.Conflict.Path, want) {
		t.Fatalf("branch conflict path = %v, want %v", opt.Fail.Conflict.Path, want)
	}
	if !opt.Pass.Feasible {
		t.Fatalf("passing a should be feasible")
	}
	// A branch already ruled out by known facts cannot distinguish anything new,
	// so such a node is not a useful test and is not recommended.
	if opt.Distinguish {
		t.Fatalf("an already-forced outcome must not count as distinguishable")
	}
	if opt.WorstSize != opt.Pass.Count {
		t.Fatalf("worst = %d, want %d", opt.WorstSize, opt.Pass.Count)
	}
}

func findOption(t *testing.T, a Analysis, node string) Option {
	t.Helper()
	for _, opt := range a.Options {
		if opt.Node == node {
			return opt
		}
	}
	t.Fatalf("missing option for %s", node)
	return Option{}
}

func TestBruteForceAgrees(t *testing.T) {
	g := mustGraph(t, map[string][]string{"r": {}, "a": {"r"}, "b": {"r"}, "z": {"a", "b"}})
	f := mustFacts(t, g, []string{"r", "a"}, []string{"z"}, nil)
	a := Analyze(g, f)
	bf, err := BruteForceCandidates(g, f)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(a.Candidates, bf) {
		t.Fatalf("structural %v != brute force %v", a.Candidates, bf)
	}
}

func TestGraphValidation(t *testing.T) {
	if _, err := NewGraph(map[string][]string{"a": {"b"}, "b": {"a"}}); err == nil {
		t.Fatalf("cycle must be rejected")
	}
	if _, err := NewGraph(map[string][]string{"a": {"missing"}}); err == nil {
		t.Fatalf("missing parent must be rejected")
	}
}

func TestEditGraphArchivesOldTests(t *testing.T) {
	sess, err := NewSession(map[string][]string{"r": {}, "a": {"r"}, "z": {"a"}}, []string{"r"}, []string{"z"}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if err := sess.Apply(EventTest, "a", Pass, ""); err != nil {
		t.Fatal(err)
	}
	if _, err := sess.EditGraph(map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}}, "new history"); err != nil {
		t.Fatal(err)
	}
	if len(sess.Facts.Verdicts) != 0 {
		t.Fatalf("new graph must start without old verdicts")
	}
	foundArchive := false
	for _, ev := range sess.History {
		if ev.Kind == EventGraphEdit && ev.Facts != nil && ev.Facts.Verdicts["a"] == Pass {
			foundArchive = true
		}
	}
	if !foundArchive {
		t.Fatalf("old test result not archived")
	}
	if sess.GraphVersion != 2 {
		t.Fatalf("graph version = %d, want 2", sess.GraphVersion)
	}
}
