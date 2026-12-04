package core

import "boolmod/internal/model"

// Seed builds the shipped demonstration library:
//
//   - m@1 / m@2 : the shared submodule a AND b vs a OR b with identical,
//     stable port IDs (a, b -> y).
//   - top@1    : two instances x and y, BOTH bound to m@1.
//   - top@2    : produced by an atomic Rebind that moves only x to m@2 while
//     y stays bound to m@1.
//   - q@1/q@2  : q@2 removes input port p, used to show a rejected rebind
//     (recovery): the whole submission is blocked and the host is untouched.
func Seed() []model.Version {
	m1 := model.Version{
		ModuleID: "m",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "b", Name: "b", Dir: model.DirIn},
			{ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: model.GateAND, Pos: model.Point{X: 220, Y: 140}}},
		Wires: []model.Wire{
			{SrcNode: "", SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcNode: "", SrcPort: "b", DstNode: "g", DstPort: "in2"},
			{SrcNode: "g", SrcPort: "out", DstNode: "", DstPort: "y"},
		},
	}
	m2 := m1
	m2.Nodes = []model.Node{{ID: "g", Kind: "gate", Gate: model.GateOR, Pos: model.Point{X: 220, Y: 140}}}
	m2.Wires = append([]model.Wire(nil), m1.Wires...)

	top1 := model.Version{
		ModuleID: "top",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "b", Name: "b", Dir: model.DirIn},
			{ID: "ox", Name: "ox", Dir: model.DirOut},
			{ID: "oy", Name: "oy", Dir: model.DirOut},
		},
		Nodes: []model.Node{
			{ID: "x", Kind: "instance", ModuleID: "m@1", Pos: model.Point{X: 240, Y: 110}},
			{ID: "y", Kind: "instance", ModuleID: "m@1", Pos: model.Point{X: 240, Y: 260}},
		},
		Wires: []model.Wire{
			{SrcNode: "", SrcPort: "a", DstNode: "x", DstPort: "a"},
			{SrcNode: "", SrcPort: "b", DstNode: "x", DstPort: "b"},
			{SrcNode: "", SrcPort: "a", DstNode: "y", DstPort: "a"},
			{SrcNode: "", SrcPort: "b", DstNode: "y", DstPort: "b"},
			{SrcNode: "x", SrcPort: "y", DstNode: "", DstPort: "ox"},
			{SrcNode: "y", SrcPort: "y", DstNode: "", DstPort: "oy"},
		},
	}

	// q keeps stable IDs a and y across versions; q@2 deletes port p.
	q1 := model.Version{
		ModuleID: "q",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "p", Name: "p", Dir: model.DirIn},
			{ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: model.GateAND, Pos: model.Point{X: 220, Y: 140}}},
		Wires: []model.Wire{
			{SrcNode: "", SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcNode: "", SrcPort: "p", DstNode: "g", DstPort: "in2"},
			{SrcNode: "g", SrcPort: "out", DstNode: "", DstPort: "y"},
		},
	}
	q2 := model.Version{
		ModuleID: "q",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "y", Name: "y", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "g", Kind: "gate", Gate: model.GateNOT, Pos: model.Point{X: 480, Y: 300}}},
		Wires: []model.Wire{
			{SrcNode: "", SrcPort: "a", DstNode: "g", DstPort: "in1"},
			{SrcNode: "g", SrcPort: "out", DstNode: "", DstPort: "y"},
		},
	}

	// host binds q@0 and has a live wire into the soon-to-be-removed port p.
	host1 := model.Version{
		ModuleID: "host",
		Ports: []model.Port{
			{ID: "a", Name: "a", Dir: model.DirIn},
			{ID: "b", Name: "b", Dir: model.DirIn},
			{ID: "oy", Name: "oy", Dir: model.DirOut},
		},
		Nodes: []model.Node{{ID: "z", Kind: "instance", ModuleID: "q@1", Pos: model.Point{X: 240, Y: 160}}},
		Wires: []model.Wire{
			{SrcNode: "", SrcPort: "a", DstNode: "z", DstPort: "a"},
			{SrcNode: "", SrcPort: "b", DstNode: "z", DstPort: "p"},
			{SrcNode: "z", SrcPort: "y", DstNode: "", DstPort: "oy"},
		},
	}

	return []model.Version{m1, m2, top1, q1, q2, host1}
}

// SeedInto commits the shipped library in dependency order into a fresh store.
func SeedInto(s *Store) error {
	for _, v := range Seed() {
		if _, err := s.Commit(v); err != nil {
			return err
		}
	}
	return nil
}
