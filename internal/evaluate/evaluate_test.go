package evaluate_test

import (
	"testing"

	"component-tree/internal/evaluate"
	"component-tree/internal/load"
	"component-tree/internal/selection"
	"component-tree/internal/tree"
)

func newEngine(t *testing.T) (*evaluate.Engine, *tree.Store, *load.Loader, *selection.Store) {
	t.Helper()
	store := tree.NewStore()
	must := func(n tree.Node) {
		if err := store.AddNode(n); err != nil {
			t.Fatalf("add %s: %v", n.ID, err)
		}
	}
	must(tree.Node{ID: "p", ParentID: tree.RootParentID, HasChild: true})
	must(tree.Node{ID: "a", ParentID: "p"})
	must(tree.Node{ID: "b", ParentID: "p", HasChild: true})
	must(tree.Node{ID: "c", ParentID: "b"})
	l := load.New(store)
	sel := selection.NewStore()
	return evaluate.New(store, l, sel), store, l, sel
}

func TestUnknownIsNeverCountedAsChecked(t *testing.T) {
	eng, _, l, sel := newEngine(t)
	_ = sel.Set("p", selection.Include)
	l.MarkLoaded(tree.RootParentID)
	l.MarkLoaded("p") // p 的直接子孙已揭示，但 b 的子孙未加载

	// p 选中，b 选中且有未加载子孙 => p 必须是 unknown，不是 checked。
	if got := eng.View("p").State; got != evaluate.Unknown {
		t.Fatalf("p state = %q, want unknown (unloaded selected descendant)", got)
	}
	if got := eng.View("b").State; got != evaluate.Unknown {
		t.Fatalf("b state = %q, want unknown", got)
	}
	// 叶子 a 已加载且继承选中 => checked。
	if got := eng.View("a").State; got != evaluate.Checked {
		t.Fatalf("a state = %q, want checked", got)
	}
}

func TestExclusionHoleMakesPartial(t *testing.T) {
	eng, _, l, sel := newEngine(t)
	l.MarkLoaded(tree.RootParentID)
	l.MarkLoaded("p")
	_ = sel.Set("p", selection.Include)
	_ = sel.Set("a", selection.Exclude)
	if got := eng.View("p").State; got != evaluate.Partial {
		t.Fatalf("p state = %q, want partial due to exclusion hole", got)
	}
	if got := eng.View("a").State; got != evaluate.Unchecked {
		t.Fatalf("a state = %q, want unchecked", got)
	}
}

func TestExportDoesNotEnumerateUnloaded(t *testing.T) {
	eng, _, l, sel := newEngine(t)
	l.MarkLoaded(tree.RootParentID)
	l.MarkLoaded("p")
	_ = sel.Set("p", selection.Include)
	doc := eng.Export()
	if doc.EnumeratedUnknown {
		t.Fatal("enumeratedUnknown must always be false")
	}
	if contains(doc.KnownIncluded, "c") {
		t.Fatal("unloaded descendant c must not appear as known member")
	}
	if !contains(doc.UnloadedScopes, "b") {
		t.Fatalf("unloaded selected scope b must be listed, got %v", doc.UnloadedScopes)
	}
	if !contains(doc.KnownIncluded, "a") {
		t.Fatal("loaded leaf a should be a known included member")
	}
}

func contains(xs []string, x string) bool {
	for _, v := range xs {
		if v == x {
			return true
		}
	}
	return false
}
