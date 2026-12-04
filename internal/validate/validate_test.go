package validate

import (
	"strings"
	"testing"

	"boolmod/internal/model"
)

type memStore map[string]model.Version

func (m memStore) Get(full string) (model.Version, bool) { v, ok := m[full]; return v, ok }

func and2Module() model.Version {
	return model.Version{
		ModuleID: "m", Version: 1,
		Ports: []model.Port{
			{ID: "a", Name: "A", Dir: model.DirIn},
			{ID: "b", Name: "B", Dir: model.DirIn},
			{ID: "y", Name: "Y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: model.GateAND}},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcPort: "b", DstNode: "g", DstPort: "in2"},
			{SrcNode: "g", SrcPort: "out", DstPort: "y"},
		},
	}
}

func TestCheckValid(t *testing.T) {
	if err := Check(and2Module(), memStore{}); err != nil {
		t.Fatalf("valid circuit rejected: %v", err)
	}
}

func TestCheckDanglingInput(t *testing.T) {
	v := and2Module()
	v.Wires = v.Wires[:1] // b -> g.in2 removed
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "wire.input.dangling") {
		t.Fatalf("expected dangling problem, got %v", err)
	}
}

func TestCheckUndrivenOutput(t *testing.T) {
	v := and2Module()
	v.Wires = v.Wires[:2]
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "wire.output.undriven") {
		t.Fatalf("expected undriven output, got %v", err)
	}
}

func TestCheckMultiDrive(t *testing.T) {
	v := and2Module()
	v.Wires = append(v.Wires, model.Wire{SrcPort: "a", DstNode: "g", DstPort: "in2"})
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "wire.input.multidrive") {
		t.Fatalf("expected multidrive, got %v", err)
	}
}

func TestCheckCombinationalCycle(t *testing.T) {
	v := model.Version{
		ModuleID: "c", Version: 1,
		Ports: []model.Port{
			{ID: "a", Dir: model.DirIn},
			{ID: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{
			{ID: "g1", Kind: "gate", Gate: model.GateAND},
			{ID: "g2", Kind: "gate", Gate: model.GateOR},
		},
		Wires: []model.Wire{
			{SrcPort: "a", DstNode: "g1", DstPort: "in1"},
			{SrcNode: "g2", SrcPort: "out", DstNode: "g1", DstPort: "in2"},
			{SrcNode: "g1", SrcPort: "out", DstNode: "g2", DstPort: "in1"},
			{SrcPort: "a", DstNode: "g2", DstPort: "in2"},
			{SrcNode: "g1", SrcPort: "out", DstPort: "y"},
		},
	}
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "circuit.cycle") {
		t.Fatalf("expected cycle, got %v", err)
	}
}

func TestCheckTooManyInputs(t *testing.T) {
	v := model.Version{ModuleID: "big", Version: 1}
	for i := 0; i < MaxRootInputs+1; i++ {
		v.Ports = append(v.Ports, model.Port{ID: "i" + string(rune('a'+i)), Dir: model.DirIn})
	}
	v.Ports = append(v.Ports, model.Port{ID: "y", Dir: model.DirOut})
	v.Nodes = []model.Node{{ID: "n", Kind: "gate", Gate: model.GateNOT}}
	v.Wires = []model.Wire{
		{SrcPort: "ia", DstNode: "n", DstPort: "in1"},
		{SrcNode: "n", SrcPort: "out", DstPort: "y"},
	}
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "port.inputs.too_many") {
		t.Fatalf("expected too-many-inputs, got %v", err)
	}
}

func TestCheckBadGateAndUnknownBinding(t *testing.T) {
	v := and2Module()
	v.Nodes[0].Gate = "NAND"
	err := Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "gate.invalid") {
		t.Fatalf("expected invalid gate, got %v", err)
	}

	v = and2Module()
	v.Nodes = []model.Node{{ID: "z", Kind: "instance", ModuleID: "missing@1"}}
	v.Wires = nil
	err = Check(v, memStore{})
	if err == nil || !strings.Contains(err.Error(), "instance.binding.missing") {
		t.Fatalf("expected missing binding, got %v", err)
	}
}

func TestDependencyCycle(t *testing.T) {
	a := model.Version{ModuleID: "a", Version: 1, Nodes: []model.Node{
		{ID: "i", Kind: "instance", ModuleID: "b@1"},
	}}
	b := model.Version{ModuleID: "b", Version: 1, Nodes: []model.Node{
		{ID: "i", Kind: "instance", ModuleID: "a@1"},
	}}
	if cyc := DependencyCycle(map[string]model.Version{"a@1": a, "b@1": b}); cyc == nil {
		t.Fatal("expected module dependency cycle")
	}
}
