package layout_test

import (
	"encoding/json"
	"strings"
	"testing"

	"layoutlab/internal/demos"
	"layoutlab/internal/layout"
)

func emptyLayout() *layout.Layout {
	return &layout.Layout{
		Schema:    1,
		ID:        "t",
		Name:      "t",
		RootState: "root",
		Keys: []layout.Key{
			{ID: "a", Base: "a", Shift: "A", Kind: "letter"},
			{ID: "x", Base: "x", Shift: "X", Kind: "letter"},
			{ID: "acute", Base: "´", Shift: "´", Kind: "dead"},
		},
		States: []layout.State{
			{ID: "root", Name: "root", Kind: layout.KindRoot, Edges: []layout.Edge{
				{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"},
				{Key: "x", Layer: layout.LayerBase, To: "root", Output: "x"},
				{Key: "acute", Layer: layout.LayerBase, To: "acute", Output: "´"},
				{Key: "acute", Layer: layout.LayerShift, To: "acute", Output: "´"},
			}},
			{ID: "acute", Name: "acute", Kind: layout.KindPrefix, Fallback: "´",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "á"},
				}},
		},
	}
}

func TestValidateAcceptsBundledDemos(t *testing.T) {
	for id, l := range demos.All() {
		v := layout.Validate(l)
		if !v.OK {
			t.Fatalf("bundled demo %s should validate, got %#v", id, v.Problems)
		}
	}
}

func TestValidateRejectsDuplicateEdge(t *testing.T) {
	l := emptyLayout()
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"})
	v := layout.Validate(l)
	if v.OK {
		t.Fatal("duplicate same-state same-key edge must be rejected")
	}
	found := false
	for _, p := range v.Problems {
		if p.Code == "edge-duplicate" && p.StateID == "root" && p.KeyID == "a" && p.Layer == "base" {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected edge-duplicate problem, got %#v", v.Problems)
	}
}

func TestValidateBaseAndShiftAreDistinctEdges(t *testing.T) {
	l := emptyLayout()
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "a", Layer: layout.LayerShift, To: "root", Output: "A"})
	v := layout.Validate(l)
	if !v.OK {
		t.Fatalf("base and shift edges for the same key are distinct: %#v", v.Problems)
	}
}

func TestValidateRejectsUnreachableState(t *testing.T) {
	l := emptyLayout()
	l.States = append(l.States, layout.State{
		ID: "island", Name: "island", Kind: layout.KindPrefix, Fallback: "~",
		Edges: []layout.Edge{{Key: "a", Layer: layout.LayerBase, To: "root", Output: "ã"}},
	})
	v := layout.Validate(l)
	if v.OK {
		t.Fatal("unreachable state must be rejected")
	}
	if !strings.Contains(joinProblems(v), "island") {
		t.Fatalf("expected unreachable problem naming island, got %s", joinProblems(v))
	}
}

func TestValidateRejectsDeadCycle(t *testing.T) {
	l := emptyLayout()
	l.States = append(l.States,
		layout.State{ID: "p", Name: "p", Kind: layout.KindPrefix,
			Edges: []layout.Edge{
				{Key: "acute", Layer: layout.LayerBase, To: "q", Output: ""},
				{Key: "acute", Layer: layout.LayerShift, To: "q", Output: ""},
			}},
		layout.State{ID: "q", Name: "q", Kind: layout.KindPrefix,
			Edges: []layout.Edge{
				{Key: "acute", Layer: layout.LayerBase, To: "p", Output: ""},
				{Key: "acute", Layer: layout.LayerShift, To: "p", Output: ""},
			}},
	)
	// Make p reachable but keep the p<->q cycle without commit exits and
	// without fallback text.
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "a", Layer: layout.LayerBase, To: "p", Output: ""})
	v := layout.Validate(l)
	if v.OK {
		t.Fatal("cycle with no commit exit must be rejected")
	}
	if !strings.Contains(joinProblems(v), "cycle-no-commit") {
		t.Fatalf("expected cycle-no-commit, got %s", joinProblems(v))
	}
}

func TestValidateAllowsCycleWithFallbackExit(t *testing.T) {
	l := emptyLayout()
	l.States = append(l.States,
		layout.State{ID: "p", Name: "p", Kind: layout.KindPrefix, Fallback: "~",
			Edges: []layout.Edge{
				{Key: "acute", Layer: layout.LayerBase, To: "q", Output: ""},
				{Key: "acute", Layer: layout.LayerShift, To: "q", Output: ""},
			}},
		layout.State{ID: "q", Name: "q", Kind: layout.KindPrefix, Fallback: "~",
			Edges: []layout.Edge{
				{Key: "a", Layer: layout.LayerBase, To: "root", Output: "ã"},
				{Key: "acute", Layer: layout.LayerBase, To: "p", Output: ""},
				{Key: "acute", Layer: layout.LayerShift, To: "p", Output: ""},
			}},
	)
	l.Keys = append(l.Keys, layout.Key{ID: "enterp", Base: "p", Shift: "P", Kind: "letter"})
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "enterp", Layer: layout.LayerBase, To: "p", Output: ""})
	v := layout.Validate(l)
	if !v.OK {
		t.Fatalf("a fallback/commit exit inside the cycle should validate: %s", joinProblems(v))
	}
}

func TestValidateRejectsSelfLoopWithNoCommitExit(t *testing.T) {
	l := emptyLayout()
	// A reachable prefix state that only loops silently onto itself. An ordinary
	// key with no edge still falls back, but the empty fallback and no commit
	// output means the loop itself can never complete a character.
	l.States = append(l.States, layout.State{
		ID: "loop", Name: "loop", Kind: layout.KindPrefix,
		Edges: []layout.Edge{
			{Key: "acute", Layer: layout.LayerBase, To: "loop", Output: ""},
			{Key: "acute", Layer: layout.LayerShift, To: "loop", Output: ""},
		},
	})
	l.Keys = append(l.Keys, layout.Key{ID: "enterloop", Base: "l", Shift: "L", Kind: "letter"})
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "enterloop", Layer: layout.LayerBase, To: "loop", Output: ""})
	v := layout.Validate(l)
	if v.OK {
		t.Fatalf("self-loop prefix with no commit exit must be rejected: %s", joinProblems(v))
	}
	if !strings.Contains(joinProblems(v), "cycle-no-commit") {
		t.Fatalf("expected cycle-no-commit, got %s", joinProblems(v))
	}
}

func TestPrefixEdgeWithTextStaysPending(t *testing.T) {
	l := emptyLayout()
	// Root → acute (dead). acute's `x` edge goes to a prefix state and carries
	// text. The text is only the pending candidate; it must not be committed.
	l.States = append(l.States, layout.State{
		ID: "mid", Name: "mid", Kind: layout.KindPrefix, Fallback: "~",
		Edges: []layout.Edge{{Key: "a", Layer: layout.LayerBase, To: "root", Output: "~a"}},
	})
	l.State("acute").Edges = append(l.State("acute").Edges,
		layout.Edge{Key: "x", Layer: layout.LayerBase, To: "mid", Output: "·"})
	s := layout.NewSession()
	s, _, err := layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	if err != nil {
		t.Fatal(err)
	}
	s, step, err := layout.Apply(l, s, layout.Op{Kind: "press", Key: "x"})
	if err != nil {
		t.Fatal(err)
	}
	if step.Body != "" || step.Pending != "´·" {
		t.Fatalf("prefix-target edge text must stay pending, got %#v", step)
	}
	if len(s.Stack) != 2 {
		t.Fatalf("want two pending levels, got %d", len(s.Stack))
	}
}

func TestValidateRejectsUnknownTargetAndKey(t *testing.T) {
	l := emptyLayout()
	l.State("root").Edges = append(l.State("root").Edges,
		layout.Edge{Key: "ghost", Layer: layout.LayerBase, To: "root", Output: "?"},
		layout.Edge{Key: "a", Layer: layout.LayerBase, To: "nowhere", Output: "?"})
	v := layout.Validate(l)
	if v.OK {
		t.Fatal("dangling edge references must be rejected")
	}
	if !strings.Contains(joinProblems(v), "edge-key-unknown") || !strings.Contains(joinProblems(v), "edge-target-unknown") {
		t.Fatalf("expected both reference problems, got %s", joinProblems(v))
	}
}

func TestCaseNormal(t *testing.T) {
	l := demos.Accent()
	s := layout.NewSession()
	var step layout.Step
	var err error
	s, step, err = layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	if err != nil {
		t.Fatal(err)
	}
	if step.Pending != "´" || step.Body != "" {
		t.Fatalf("pending mark should preview ´ without committing, got pending=%q body=%q", step.Pending, step.Body)
	}
	s, step, err = layout.Apply(l, s, layout.Op{Kind: "press", Key: "x"})
	if err != nil {
		t.Fatal(err)
	}
	if step.Body != "´x" || step.State != "root" || step.Fallback != "´" {
		t.Fatalf("normal case: want body ´x, root, fallback ´; got %#v", step)
	}
}

func TestCaseCounterexample(t *testing.T) {
	l := demos.Double()
	s := layout.NewSession()
	var err error
	var step layout.Step
	s, _, err = layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	if err != nil {
		t.Fatal(err)
	}
	s, step, err = layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	if step.State != "double" || len(s.Stack) != 2 {
		t.Fatalf("want two pending levels ending at double, got %#v", step)
	}
	before := step.Body
	s, step, err = layout.Apply(l, s, layout.Op{Kind: "backspace"})
	if err != nil {
		t.Fatal(err)
	}
	if step.State != "acute" {
		t.Fatalf("backspace should retreat one level to acute, got %s", step.State)
	}
	if step.Body != before || step.Body != "" {
		t.Fatalf("backspace must not edit committed body: before=%q after=%q", before, step.Body)
	}
	if len(s.Stack) != 1 {
		t.Fatalf("want one pending level after backspace, got %d", len(s.Stack))
	}
}

func TestSwitchToSameLayerKeepsPrefix(t *testing.T) {
	l := demos.Accent()
	s := layout.NewSession()
	s, _, _ = layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	s, step, err := layout.Apply(l, s, layout.Op{Kind: "switch-layer", Layer: "base"})
	if err != nil {
		t.Fatal(err)
	}
	if len(s.Stack) != 1 || step.State != "acute" {
		t.Fatalf("selecting the already-active layer must not cancel the prefix, got %#v", step)
	}
}

func TestCaseRecovery(t *testing.T) {
	l := demos.Accent()
	s := layout.NewSession()
	s, _, _ = layout.Apply(l, s, layout.Op{Kind: "press", Key: "acute"})
	if s.CurrentState(l) != "acute" {
		t.Fatalf("want acute prefix, got %s", s.CurrentState(l))
	}
	s, step, err := layout.Apply(l, s, layout.Op{Kind: "switch-layer", Layer: "shift"})
	if err != nil {
		t.Fatal(err)
	}
	if len(s.Stack) != 0 || step.Body != "" || step.Output != "" {
		t.Fatalf("switch-layer must cancel prefix with no ´ output, got %#v", step)
	}
	if s.Layer != "shift" {
		t.Fatalf("want shift layer, got %s", s.Layer)
	}
}

func joinProblems(v layout.Validation) string {
	b, _ := json.Marshal(v.Problems)
	return string(b)
}
