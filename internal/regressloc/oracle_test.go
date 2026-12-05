package regressloc

import (
	"reflect"
	"testing"
)

func TestOracleIsNotAFactUntilReleased(t *testing.T) {
	oracle := map[string]Verdict{"a": Pass, "b": Fail}
	sess, err := NewSessionWithOracle(
		map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
		[]string{"r"}, []string{"z"}, nil, oracle)
	if err != nil {
		t.Fatal(err)
	}
	a, err := sess.Analyze()
	if err != nil {
		t.Fatal(err)
	}
	// Nothing is known about a or b yet.
	if len(a.Candidates) != 3 {
		t.Fatalf("candidates = %v, want a,b,z", a.Candidates)
	}
	if got := sess.Releasable(); len(got) != 2 || got[0].Node != "a" || got[1].Node != "b" {
		t.Fatalf("releasable = %v, want a,b", got)
	}

	if err := sess.Apply(EventRelease, "a", Unknown, "release a"); err != nil {
		t.Fatal(err)
	}
	if sess.Facts.Verdicts["a"] != Pass {
		t.Fatalf("release must record the oracle verdict")
	}
	if sess.Released["a"] != true {
		t.Fatalf("released marker missing")
	}
	got := sess.Releasable()
	if len(got) != 1 || got[0].Node != "b" || got[0].Verdict != "fail" {
		t.Fatalf("after release releasable = %v", got)
	}
	// Releasing twice is rejected; releasing an unknown node is rejected.
	if err := sess.Apply(EventRelease, "a", Unknown, ""); err == nil {
		t.Fatalf("double release must fail")
	}
	if err := sess.Apply(EventRelease, "z", Unknown, ""); err == nil {
		t.Fatalf("releasing a node without oracle entry must fail")
	}
	// The release is archived with the deliberation that preceded it.
	var ev *Event
	for i := range sess.History {
		if sess.History[i].Kind == EventRelease {
			ev = &sess.History[i]
		}
	}
	if ev == nil || ev.Verdict != "pass" || ev.Decision == nil {
		t.Fatalf("release event incomplete: %+v", ev)
	}
	if want := []string{"b", "z"}; !reflect.DeepEqual(ev.Decision.Pass.Candidates, want) {
		t.Fatalf("archived pass branch = %v, want %v", ev.Decision.Pass.Candidates, want)
	}
}

func TestOracleValuesAreValidated(t *testing.T) {
	if _, err := NewSessionWithOracle(
		map[string][]string{"r": {}, "a": {"r"}}, nil, nil, nil,
		map[string]Verdict{"missing": Pass}); err == nil {
		t.Fatalf("oracle referencing a missing node must be rejected")
	}
	if _, err := NewSessionWithOracle(
		map[string][]string{"r": {}, "a": {"r"}}, nil, nil, nil,
		map[string]Verdict{"a": Unknown}); err == nil {
		t.Fatalf("oracle with unknown verdict must be rejected")
	}
}
