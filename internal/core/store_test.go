package core

import (
	"strings"
	"testing"

	"boolmod/internal/model"
)

func seeded(t *testing.T) *Store {
	t.Helper()
	s := NewStore()
	if err := SeedInto(s); err != nil {
		t.Fatalf("seed: %v", err)
	}
	return s
}

func TestSeedAndVersions(t *testing.T) {
	s := seeded(t)
	mods := s.List()
	got := map[string][]int{}
	for _, m := range mods {
		got[m.ModuleID] = m.Versions
	}
	want := map[string][]int{
		"m": {1, 2}, "top": {1}, "q": {1, 2}, "host": {1},
	}
	for k, v := range want {
		if len(got[k]) != len(v) {
			t.Fatalf("module %s versions = %v, want %v", k, got[k], v)
		}
	}
}

func TestRebindIsAtomicAndOldBindingsSurvive(t *testing.T) {
	s := seeded(t)
	// The shared-submodule scenario: only x moves from m@1 to m@2; y stays.
	top2, err := s.Rebind("top", 1, []RebindChange{{NodeID: "x", FullID: "m@2"}})
	if err != nil {
		t.Fatalf("rebind: %v", err)
	}
	if top2.Version != 2 {
		t.Fatalf("rebind must create a new immutable version, got %d", top2.Version)
	}
	bindings := map[string]string{}
	for _, n := range top2.Nodes {
		bindings[n.ID] = n.ModuleID
	}
	if bindings["x"] != "m@2" || bindings["y"] != "m@1" {
		t.Fatalf("x must be m@2 and y must remain m@1, got %v", bindings)
	}
	// The previous revision is untouched and still fully resolvable.
	top1, ok := s.Get("top@1")
	if !ok {
		t.Fatal("top@1 must remain available after rebind")
	}
	for _, n := range top1.Nodes {
		if n.ModuleID != "m@1" {
			t.Fatalf("top@1 binding mutated: %s -> %s", n.ID, n.ModuleID)
		}
	}
	// Behaviour: on the smallest counterexample, only ox changes.
	out, _, err := s.Eval("top@2", map[string]bool{"a": false, "b": true})
	if err != nil {
		t.Fatal(err)
	}
	if !out["ox"] || out["oy"] {
		t.Fatalf("upgraded x yields OR=true, legacy y still AND=false: %+v", out)
	}
}

func TestRebindRejectsRemovedPortAndKeepsEverything(t *testing.T) {
	s := seeded(t)
	_, err := s.Rebind("host", 1, []RebindChange{{NodeID: "z", FullID: "q@2"}})
	if err == nil || !strings.Contains(err.Error(), "rebind.port.removed") {
		t.Fatalf("removed port must block the whole submission, got %v", err)
	}
	// No new host version exists, the instance and its wire into p remain.
	if _, ok := s.Get("host@2"); ok {
		t.Fatal("rejected rebind must not create a half-updated version")
	}
	host1, _ := s.Get("host@1")
	if host1.Nodes[0].ModuleID != "q@1" {
		t.Fatalf("original binding must survive rejection, got %s", host1.Nodes[0].ModuleID)
	}
	if len(host1.Wires) != 3 {
		t.Fatalf("original wiring must survive rejection, got %d wires", len(host1.Wires))
	}
}

func TestRebindRejectsDanglingInput(t *testing.T) {
	s := seeded(t)
	// Build r@1 (two inputs) then r@2 where the second input port ID changed;
	// the host wire targeting the old ID becomes dangling.
	r1 := model.Version{
		ModuleID: "r",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn}, {ID: "b", Name: "b", Dir: model.DirIn}, {ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: model.GateAND}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcPort: "b", DstNode: "g", DstPort: "in2"},
			{SrcNode: "g", SrcPort: "out", DstPort: "y"},
		},
	}
	if _, err := s.Commit(r1); err != nil {
		t.Fatal(err)
	}
	r2 := r1
	r2.Ports = []model.Port{
		{ID: "a", Name: "a", Dir: model.DirIn}, {ID: "c", Name: "c", Dir: model.DirIn}, {ID: "y", Name: "y", Dir: model.DirOut},
	}
	r2.Wires = []model.Wire{
		{SrcPort: "a", DstNode: "g", DstPort: "in1"},
		{SrcPort: "c", DstNode: "g", DstPort: "in2"},
		{SrcNode: "g", SrcPort: "out", DstPort: "y"},
	}
	if _, err := s.Commit(r2); err != nil {
		t.Fatal(err)
	}
	h := model.Version{
		ModuleID: "h",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn}, {ID: "b", Name: "b", Dir: model.DirIn}, {ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "z", Kind: "instance", ModuleID: "r@1"}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "z", DstPort: "a"},
			{SrcPort: "b", DstNode: "z", DstPort: "b"},
			{SrcNode: "z", SrcPort: "y", DstPort: "y"},
		},
	}
	if _, err := s.Commit(h); err != nil {
		t.Fatal(err)
	}
	_, err := s.Rebind("h", 1, []RebindChange{{NodeID: "z", FullID: "r@2"}})
	if err == nil || (!strings.Contains(err.Error(), "rebind.port.removed") &&
		!strings.Contains(err.Error(), "wire.input.dangling")) {
		t.Fatalf("removed/renamed port must be rejected, got %v", err)
	}
}

func TestRenameKeepsStablePortIDs(t *testing.T) {
	s := seeded(t)
	m1, _ := s.Get("m@1")
	m2 := m1
	m2.Ports[0].Name = "第一个输入" // display name changes, ID stays "a"
	committed, err := s.Commit(m2)
	if err != nil {
		t.Fatal(err)
	}
	if committed.Version != 3 || committed.Ports[0].ID != "a" || committed.Ports[0].Name != "第一个输入" {
		t.Fatalf("rename must preserve the stable ID: %+v", committed.Ports[0])
	}
	// Equivalence is keyed on IDs, not names.
	rep, err := s.Compare("m@1", "m@3")
	if err != nil {
		t.Fatal(err)
	}
	if !rep.Equivalent || rep.Checked != 4 {
		t.Fatalf("renaming display names must keep modules equivalent, got %+v", rep)
	}
}

func TestCommitRejectsModuleDependencyCycle(t *testing.T) {
	s := seeded(t)
	// First a valid loop@1, then loop@2 instantiating loop@1: the merged
	// library contains loop -> loop and must be rejected before expansion.
	base := model.Version{
		ModuleID: "loop",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn}, {ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "n", Kind: "gate", Gate: model.GateNOT}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "n", DstPort: "in1"},
			{SrcNode: "n", SrcPort: "out", DstPort: "y"},
		},
	}
	if _, err := s.Commit(base); err != nil {
		t.Fatal(err)
	}
	self := model.Version{
		ModuleID: "loop",
		Ports:    base.Ports,
		Nodes:    []model.Node{{ID: "z", Kind: "instance", ModuleID: "loop@1"}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "z", DstPort: "a"},
			{SrcNode: "z", SrcPort: "y", DstPort: "y"},
		},
	}
	_, err := s.Commit(self)
	if err == nil || !strings.Contains(err.Error(), "dependency.cycle") {
		t.Fatalf("module-level dependency cycle must be rejected, got %v", err)
	}
}
