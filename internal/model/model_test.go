package model

import "testing"

func TestLazyUnknownThenInherit(t *testing.T) {
	m := New()
	root, _ := m.AddRoot("p", "P", "module", true)
	_ = root
	tok, err := m.RequestChildren("p")
	if err != nil {
		t.Fatal(err)
	}
	if err := m.SetIntent("p", IntentInclude); err != nil {
		t.Fatal(err)
	}
	// Before the held reply is released, p's included subtree is unknown.
	st, _ := m.EffectiveState("p")
	if st != StateUnknown {
		t.Fatalf("before load: want unknown, got %s", st)
	}
	if err := m.ResolveChildren(tok, []ChildSpec{
		{ID: "a", Name: "A", HasChildren: false},
		{ID: "b", Name: "B", HasChildren: false},
	}); err != nil {
		t.Fatal(err)
	}
	attached, err := m.ReleasePending(tok)
	if err != nil || !attached {
		t.Fatalf("release: attached=%v err=%v", attached, err)
	}
	for _, id := range []string{"a", "b"} {
		eff, _ := m.EffectiveIntent(id)
		if eff != IntentInclude {
			t.Fatalf("%s should inherit include, got %s", id, eff)
		}
	}
	st, _ = m.EffectiveState("p")
	if st != StateAll {
		t.Fatalf("after load: want all, got %s", st)
	}
}

func TestExcludeDescendantPartial(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", true)
	_, _ = m.AddChild("p", "a", "A", "component", false)
	_, _ = m.AddChild("p", "b", "B", "component", false)
	_ = m.MarkLoaded("p")
	_ = m.SetIntent("p", IntentInclude)
	_ = m.SetIntent("a", IntentExclude)
	if st, _ := m.EffectiveState("a"); st != StateNone {
		t.Fatalf("a: want none got %s", st)
	}
	if st, _ := m.EffectiveState("b"); st != StateAll {
		t.Fatalf("b: want all got %s", st)
	}
	if st, _ := m.EffectiveState("p"); st != StatePartial {
		t.Fatalf("p: want partial got %s", st)
	}
	// A brand-new future descendant still inherits the include.
	_, _ = m.AddChild("p", "c", "C", "component", false)
	if eff, _ := m.EffectiveIntent("c"); eff != IntentInclude {
		t.Fatalf("future child c: want include got %s", eff)
	}
}

func TestMoveAndStaleReply(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", true)
	_, _ = m.AddRoot("q", "Q", "module", true)
	_, _ = m.AddChild("p", "x", "X", "service", false)
	_ = m.SetIntent("p", IntentInclude)
	_ = m.SetIntent("q", IntentExclude)
	_ = m.SetIntent("x", IntentExclude) // explicit intent survives the move

	// Held reply from the old relationship p@old.
	tok, _ := m.RequestChildren("p")
	oldVersion := m.relVersions["p"]
	if err := m.Move("x", "q"); err != nil {
		t.Fatal(err)
	}
	if m.relVersions["p"] == oldVersion {
		t.Fatal("move must bump the parent relationship version")
	}
	// Old reply arrives late with a child spec for x: it must not re-hang x.
	_ = m.ResolveChildren(tok, []ChildSpec{{ID: "x", Name: "X", HasChildren: false}})
	attached, err := m.ReleasePending(tok)
	if err != nil {
		t.Fatal(err)
	}
	if attached {
		t.Fatal("stale reply must be invalidated, not attached")
	}
	x, _ := m.Get("x")
	if x.ParentID != "q" {
		t.Fatalf("x must stay under q, got parent %s", x.ParentID)
	}
	kids, _ := m.Children("p")
	if len(kids) != 0 {
		t.Fatalf("p must not regain x, children=%v", kids)
	}
	// x inherits q's exclude; its own explicit exclude is still recorded.
	if m.intents["x"] != IntentExclude {
		t.Fatal("x explicit intent must be retained")
	}
	if eff, _ := m.EffectiveIntent("x"); eff != IntentExclude {
		t.Fatalf("x effective: want exclude got %s", eff)
	}
}

func TestMoveInheritsNewAncestorIntent(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", false)
	_, _ = m.AddRoot("q", "Q", "module", true)
	_, _ = m.AddChild("p", "x", "X", "service", false)
	_ = m.SetIntent("q", IntentInclude)
	if err := m.Move("x", "q"); err != nil {
		t.Fatal(err)
	}
	if eff, _ := m.EffectiveIntent("x"); eff != IntentInclude {
		t.Fatalf("x should inherit q include, got %s", eff)
	}
}

func TestExportDoesNotClaimUnknown(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", true)
	_ = m.SetIntent("p", IntentInclude)
	ex := m.Export()
	if ex.KnownComplete {
		t.Fatal("unloaded included subtree must make knownComplete=false")
	}
	if len(ex.UnknownScopes) != 1 || ex.UnknownScopes[0].NodeID != "p" {
		t.Fatalf("want one unknown scope p, got %+v", ex.UnknownScopes)
	}
	if len(ex.Included) != 1 {
		t.Fatalf("only the known node p may be enumerated, got %+v", ex.Included)
	}
}

func TestReopenRecomputesFromIntents(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", true)
	_, _ = m.AddChild("p", "a", "A", "component", false)
	_ = m.MarkLoaded("p")
	_ = m.SetIntent("p", IntentInclude)
	_ = m.SetIntent("a", IntentExclude)
	snap := m.Snapshot()
	m2 := Restore(snap)
	if st, _ := m2.EffectiveState("p"); st != StatePartial {
		t.Fatalf("reopened p: want partial got %s", st)
	}
	if st, _ := m2.EffectiveState("a"); st != StateNone {
		t.Fatalf("reopened a: want none got %s", st)
	}
}

func TestExcludedUnloadedBranchIsNotUnknown(t *testing.T) {
	m := New()
	_, _ = m.AddRoot("p", "P", "module", true)
	_, _ = m.AddRoot("q", "Q", "module", true)
	_ = m.SetIntent("q", IntentInclude)
	_, _ = m.AddChild("q", "z", "Z", "component", false)
	// p is never selected: its unloaded children are deterministically none.
	if st, _ := m.EffectiveState("p"); st != StateNone {
		t.Fatalf("unselected unloaded p: want none got %s", st)
	}
}
