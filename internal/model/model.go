// Package model defines the immutable versioned data model of hierarchical
// boolean modules. Nothing in this package performs validation or mutation.
package model

// Direction of a port as seen from inside its owning module.
type Direction string

const (
	DirIn  Direction = "in"
	DirOut Direction = "out"
)

// Gate is the only set of allowed primitive gates.
type Gate string

const (
	GateAND Gate = "AND"
	GateOR  Gate = "OR"
	GateNOT Gate = "NOT"
	GateXOR Gate = "XOR"
)

// ValidGate reports whether g is one of AND/OR/NOT/XOR.
func ValidGate(g Gate) bool {
	switch g {
	case GateAND, GateOR, GateNOT, GateXOR:
		return true
	}
	return false
}

// Arity returns the required number of inputs of a primitive gate.
func (g Gate) Arity() int {
	if g == GateNOT {
		return 1
	}
	return 2
}

// Port has a stable identity (ID) that survives renames across versions and a
// user-editable display name that never participates in connection identity.
type Port struct {
	ID   string    `json:"id"`
	Name string    `json:"name"`
	Dir  Direction `json:"dir"`
}

// Node is either a primitive gate or a module instance. Exactly one of
// Gate/ModuleID is non-empty. Pos is purely cosmetic and must never affect
// evaluation, equivalence checking or counterexample traces.
type Node struct {
	ID       string `json:"id"`
	Kind     string `json:"kind"` // "gate" | "instance"
	Gate     Gate   `json:"gate,omitempty"`
	ModuleID string `json:"moduleId,omitempty"` // bound module version: "moduleID@version"
	Pos      Point  `json:"pos"`
}

// Point is editor-only layout data.
type Point struct {
	X float64 `json:"x"`
	Y float64 `json:"y"`
}

// IsGate reports whether the node is a primitive gate.
func (n Node) IsGate() bool { return n.Kind == "gate" }

// Wire is a single directed connection: the output of SrcNode/SrcPort drives
// the input DstNode/DstPort. SrcNode/DstNode may be "" to denote module ports
// ("" = the module boundary).
type Wire struct {
	SrcNode string `json:"srcNode"`
	SrcPort string `json:"srcPort"`
	DstNode string `json:"dstNode"`
	DstPort string `json:"dstPort"`
}

// Version is one frozen, immutable revision of a module. Editing a module
// always produces a new Version with an incremented Version number; existing
// instances stay bound to the old revision and are never silently rewritten.
type Version struct {
	ModuleID string `json:"moduleId"`
	Version  int    `json:"version"`
	Ports    []Port `json:"ports"`
	Nodes    []Node `json:"nodes"`
	Wires    []Wire `json:"wires"`
}

// FullID returns the version-qualified identifier used by instance bindings.
func (v Version) FullID() string { return v.ModuleID + "@" + itoa(v.Version) }

// PortByID looks up a port by its stable ID.
func (v Version) PortByID(id string) (Port, bool) {
	for _, p := range v.Ports {
		if p.ID == id {
			return p, true
		}
	}
	return Port{}, false
}

// NodeByID looks up an interior node.
func (v Version) NodeByID(id string) (Node, bool) {
	for _, n := range v.Nodes {
		if n.ID == id {
			return n, true
		}
	}
	return Node{}, false
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	neg := i < 0
	if neg {
		i = -i
	}
	var b [24]byte
	pos := len(b)
	for i > 0 {
		pos--
		b[pos] = byte('0' + i%10)
		i /= 10
	}
	if neg {
		pos--
		b[pos] = '-'
	}
	return string(b[pos:])
}
