package eval

import (
	"strings"
	"testing"

	"boolmod/internal/model"
)

type memStore map[string]model.Version

func (m memStore) Get(full string) (model.Version, bool) { v, ok := m[full]; return v, ok }

func gateMod(id string, gate model.Gate) model.Version {
	return model.Version{
		ModuleID: id, Version: 1,
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "b", Name: "b", Dir: model.DirIn},
			{ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: gate, Pos: model.Point{X: 1, Y: 2}}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcPort: "b", DstNode: "g", DstPort: "in2"},
			{SrcNode: "g", SrcPort: "out", DstPort: "y"},
		},
	}
}

func compile(t *testing.T, store memStore, v model.Version) *Compiled {
	t.Helper()
	c, err := NewCompiler(store).Compile(v)
	if err != nil {
		t.Fatalf("compile %s: %v", v.FullID(), err)
	}
	return c
}

func TestCompareCounterexampleLexicographic(t *testing.T) {
	and := gateMod("m", model.GateAND)
	or := gateMod("m", model.GateOR)
	or.Version = 2
	store := memStore{"m@1": and, "m@2": or}
	c1 := compile(t, store, and)
	c2 := compile(t, store, or)
	rep := Compare(c1, c2, and, or)
	if !rep.Compatible || rep.Equivalent {
		t.Fatalf("expected mismatch, got %+v", rep)
	}
	if vec := bits(rep.Counterexample); vec != "01" {
		t.Fatalf("lexicographically smallest vector must be 01, got %s", vec)
	}
	if rep.Checked != 2 || rep.FirstDiffOutput != "y" {
		t.Fatalf("unexpected report metadata: %+v", rep)
	}
	if !rep.NewOutputs["y"] || rep.OldOutputs["y"] {
		t.Fatalf("old 0 / new 1 expected, got %+v %+v", rep.OldOutputs, rep.NewOutputs)
	}
	if rep.OldTrace == nil || rep.OldTrace.Kind != "port" || len(rep.OldTrace.Children) != 1 {
		t.Fatalf("trace must expand the output to its driving gate: %+v", rep.OldTrace)
	}
	gate := rep.OldTrace.Children[0]
	if gate.Gate != model.GateAND {
		t.Fatalf("trace must reach the AND gate inside the hierarchy, got %+v", gate)
	}
}

func TestCompareEquivalentForms(t *testing.T) {
	// x XOR y  ==  (x OR y) AND NOT(x AND y), built hierarchically.
	xor := gateMod("m", model.GateXOR)
	store := memStore{"m@1": xor}

	equiv := model.Version{
		ModuleID: "m", Version: 2,
		Ports: xor.Ports,
		Nodes: []model.Node{
			{ID: "o", Kind: "gate", Gate: model.GateOR},
			{ID: "a", Kind: "gate", Gate: model.GateAND},
			{ID: "n", Kind: "gate", Gate: model.GateNOT},
			{ID: "r", Kind: "gate", Gate: model.GateAND},
		},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "o", DstPort: "in1"},
			{SrcPort: "b", DstNode: "o", DstPort: "in2"},
			{SrcPort: "a", DstNode: "a", DstPort: "in1"},
			{SrcPort: "b", DstNode: "a", DstPort: "in2"},
			{SrcNode: "a", SrcPort: "out", DstNode: "n", DstPort: "in1"},
			{SrcNode: "o", SrcPort: "out", DstNode: "r", DstPort: "in1"},
			{SrcNode: "n", SrcPort: "out", DstNode: "r", DstPort: "in2"},
			{SrcNode: "r", SrcPort: "out", DstPort: "y"},
		},
	}
	store["m@2"] = equiv
	rep := Compare(compile(t, store, xor), compile(t, store, equiv), xor, equiv)
	if !rep.Compatible || !rep.Equivalent || rep.Checked != 4 {
		t.Fatalf("expected equivalence over 4 vectors, got %+v", rep)
	}
}

func TestCompareInterfaceIncompatible(t *testing.T) {
	and := gateMod("m", model.GateAND)
	other := and
	other.Version = 2
	other.Ports = other.Ports[:2] // output y removed
	store := memStore{"m@1": and, "m@2": other}
	rep := Compare(compile(t, store, and), compile(t, store, other), and, other)
	if rep.Compatible || !strings.Contains(rep.Reason, "接口不兼容") {
		t.Fatalf("expected interface incompatibility, got %+v", rep)
	}
}

func TestLayoutDoesNotAffectResult(t *testing.T) {
	v1 := gateMod("m", model.GateAND)
	v2 := v1
	v2.Version = 2
	v2.Nodes[0].Pos = model.Point{X: 999, Y: 888} // nodes shuffled in the editor
	store := memStore{"m@1": v1, "m@2": v2}
	rep := Compare(compile(t, store, v1), compile(t, store, v2), v1, v2)
	if !rep.Equivalent || rep.Checked != 4 {
		t.Fatalf("repositioning nodes must not change semantics, got %+v", rep)
	}
}

func TestHierarchicalEvalFrames(t *testing.T) {
	sub := gateMod("sub", model.GateAND)
	store := memStore{"sub@1": sub}
	top := model.Version{
		ModuleID: "top", Version: 1,
		Ports: sub.Ports,
		Nodes: []model.Node{{ID: "i", Kind: "instance", ModuleID: "sub@1"}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "i", DstPort: "a"},
			{SrcPort: "b", DstNode: "i", DstPort: "b"},
			{SrcNode: "i", SrcPort: "y", DstPort: "y"},
		},
	}
	out, frames, err := compile(t, store, top).Eval(map[string]bool{"a": true, "b": false})
	if err != nil {
		t.Fatal(err)
	}
	if out["y"] {
		t.Fatalf("AND(true,false) must be false")
	}
	if len(frames) != 2 || frames[1].FullID != "sub@1" {
		t.Fatalf("expected root + nested frame, got %+v", frames)
	}
	if frames[1].Path[0] != "i" || frames[1].Values["g.out"] {
		t.Fatalf("nested frame must carry the instance path and gate value: %+v", frames[1])
	}
}

func bits(vs []BitValue) string {
	s := ""
	for _, v := range vs {
		s += string('0' + v.Bit)
	}
	return s
}
