// Package eval compiles validated module versions into memoized boolean
// evaluators and implements exhaustive equivalence checking without any
// external solver. Editor layout (node Pos) is never read here.
package eval

import (
	"sort"

	"boolmod/internal/model"
	"boolmod/internal/validate"
)

// Store is the read-only version lookup shared with validate.
type Store interface {
	Get(fullID string) (model.Version, bool)
}

type gateNode struct {
	id   string
	gate model.Gate
	in   []string // local pin keys of inputs
	out  string   // local pin key of output
}

type instNode struct {
	id     string
	fullID string
	// submodule port ID -> local pin key driving that input
	inMap map[string]string
	// submodule output port ID -> local pin key of instance output
	outMap map[string]string
}

// Compiled is a memoized, topologically ordered module evaluator.
type Compiled struct {
	v         model.Version
	gates     []gateNode
	insts     []instNode
	sub       map[string]*Compiled // instance node ID -> compiled dependency
	inputIDs  []string
	outputIDs []string
	// pin key "nodeID.pinID" or bare port ID; wire lookup:
	driver map[string]string // input pin key -> driver output pin key
}

// Compiler memoizes compiled versions across a comparison session.
type Compiler struct {
	store Store
	cache map[string]*Compiled
}

// NewCompiler creates a Compiler backed by store.
func NewCompiler(store Store) *Compiler {
	return &Compiler{store: store, cache: map[string]*Compiled{}}
}

// Compile resolves v and every transitive instance dependency. A dependency
// cycle is impossible for committed data (validate.DependencyCycle runs at
// commit time); a depth guard remains as defence in depth.
func (c *Compiler) Compile(v model.Version) (*Compiled, error) {
	return c.compile(v.FullID(), v, 0)
}

const maxDepth = 256

func (c *Compiler) compile(fullID string, v model.Version, depth int) (*Compiled, error) {
	if cm, ok := c.cache[fullID]; ok {
		return cm, nil
	}
	if depth > maxDepth {
		return nil, &validate.Error{Problems: []validate.Problem{{
			Code: "dependency.too_deep", Message: "实例层级超过上限，疑似依赖环",
		}}}
	}
	cm := &Compiled{
		v:      v,
		sub:    map[string]*Compiled{},
		driver: map[string]string{},
	}
	for _, p := range v.Ports {
		switch p.Dir {
		case model.DirIn:
			cm.inputIDs = append(cm.inputIDs, p.ID)
		case model.DirOut:
			cm.outputIDs = append(cm.outputIDs, p.ID)
		}
	}
	sort.Strings(cm.inputIDs)
	sort.Strings(cm.outputIDs)

	byID := map[string]model.Node{}
	for _, n := range v.Nodes {
		byID[n.ID] = n
	}
	for _, w := range v.Wires {
		src := pinKey(w.SrcNode, w.SrcPort)
		dst := pinKey(w.DstNode, w.DstPort)
		cm.driver[dst] = src
	}
	for _, n := range v.Nodes {
		switch n.Kind {
		case "gate":
			g := gateNode{id: n.ID, gate: n.Gate, out: pinKey(n.ID, "out")}
			for i := 0; i < n.Gate.Arity(); i++ {
				g.in = append(g.in, pinKey(n.ID, gatePin(i)))
			}
			cm.gates = append(cm.gates, g)
		case "instance":
			dep, ok := c.store.Get(n.ModuleID)
			if !ok {
				return nil, &validate.Error{Problems: []validate.Problem{{
					Code: "instance.binding.missing", Message: "实例 " + n.ID + " 绑定缺失: " + n.ModuleID,
				}}}
			}
			sub, err := c.compile(dep.FullID(), dep, depth+1)
			if err != nil {
				return nil, err
			}
			in := instNode{id: n.ID, fullID: n.ModuleID, inMap: map[string]string{}, outMap: map[string]string{}}
			for _, p := range dep.Ports {
				if p.Dir == model.DirIn {
					in.inMap[p.ID] = pinKey(n.ID, p.ID)
				} else {
					in.outMap[p.ID] = pinKey(n.ID, p.ID)
				}
			}
			cm.insts = append(cm.insts, in)
			cm.sub[n.ID] = sub
		}
	}
	// Deterministic order; semantics rely on the driver map, not slice order.
	sort.Slice(cm.gates, func(i, j int) bool { return cm.gates[i].id < cm.gates[j].id })
	sort.Slice(cm.insts, func(i, j int) bool { return cm.insts[i].id < cm.insts[j].id })
	c.cache[fullID] = cm
	return cm, nil
}

func gatePin(i int) string {
	return "in" + itoa(i+1)
}

func pinKey(node, port string) string {
	if node == "" {
		return port
	}
	return node + "." + port
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var b [20]byte
	p := len(b)
	for i > 0 {
		p--
		b[p] = byte('0' + i%10)
		i /= 10
	}
	return string(b[p:])
}

// Frame records every pin value observed during one hierarchical evaluation,
// keyed by the instance path from the root. It powers divergence traces.
type Frame struct {
	Path   []string        `json:"path"`
	FullID string          `json:"fullId"`
	Values map[string]bool `json:"values"`
}

func newFrame(path []string, fullID string) *Frame {
	return &Frame{Path: append([]string{}, path...), FullID: fullID, Values: map[string]bool{}}
}

// Eval runs the circuit for one input assignment. input maps root input port
// IDs to booleans; every frame (including nested instance calls) is returned
// so the UI can expand the hierarchical trace.
func (cm *Compiled) Eval(input map[string]bool) (map[string]bool, []*Frame, error) {
	frames := []*Frame{}
	out, err := cm.eval(input, nil, &frames)
	if err != nil {
		return nil, nil, err
	}
	return out, frames, nil
}

func (cm *Compiled) eval(input map[string]bool, path []string, frames *[]*Frame) (map[string]bool, error) {
	if path == nil {
		path = []string{}
	}
	fr := newFrame(path, cm.v.FullID())
	*frames = append(*frames, fr)
	val := map[string]bool{}
	for id, b := range input {
		val[id] = b
		fr.Values[id] = b
	}

	resolve := func(key string) (bool, bool) {
		if b, ok := val[key]; ok {
			return b, true
		}
		src, ok := cm.driver[key]
		if !ok {
			return false, false
		}
		b, ok := val[src]
		return b, ok
	}

	// Iterate gates then instances until every pin settles. The validated
	// circuit is acyclic, so this fixed point is a topological evaluation.
	pendingGates := append([]gateNode(nil), cm.gates...)
	pendingInsts := append([]instNode(nil), cm.insts...)
	for rounds := len(cm.gates) + len(cm.insts) + 2; rounds > 0; rounds-- {
		moved := false

		nextGates := pendingGates[:0]
		for _, g := range pendingGates {
			args := make([]bool, 0, len(g.in))
			ready := true
			for _, k := range g.in {
				b, ok := resolve(k)
				if !ok {
					ready = false
					break
				}
				args = append(args, b)
			}
			if !ready {
				nextGates = append(nextGates, g)
				continue
			}
			r := applyGate(g.gate, args)
			val[g.out] = r
			fr.Values[g.out] = r
			moved = true
		}
		pendingGates = nextGates

		nextInsts := pendingInsts[:0]
		for _, in := range pendingInsts {
			sub := cm.sub[in.id]
			args := map[string]bool{}
			ready := true
			for portID, localKey := range in.inMap {
				b, ok := resolve(localKey)
				if !ok {
					ready = false
					break
				}
				args[portID] = b
			}
			if !ready {
				nextInsts = append(nextInsts, in)
				continue
			}
			subOut, err := sub.eval(args, append(fr.Path, in.id), frames)
			if err != nil {
				return nil, err
			}
			for portID, localKey := range in.outMap {
				b := subOut[portID]
				val[localKey] = b
				fr.Values[localKey] = b
			}
			moved = true
		}
		pendingInsts = nextInsts

		if !moved {
			break
		}
	}
	if len(pendingGates) > 0 || len(pendingInsts) > 0 {
		return nil, &validate.Error{Problems: []validate.Problem{{
			Code: "circuit.unsettled", Message: "求值无法收敛，电路中存在环路",
		}}}
	}

	out := map[string]bool{}
	for _, id := range cm.outputIDs {
		b, ok := resolve(id)
		if !ok {
			return nil, &validate.Error{Problems: []validate.Problem{{
				Code: "wire.output.undriven", Message: "输出 " + id + " 无驱动",
			}}}
		}
		out[id] = b
		fr.Values[id] = b
	}
	return out, nil
}

func applyGate(g model.Gate, a []bool) bool {
	switch g {
	case model.GateAND:
		return a[0] && a[1]
	case model.GateOR:
		return a[0] || a[1]
	case model.GateXOR:
		return a[0] != a[1]
	case model.GateNOT:
		return !a[0]
	}
	return false
}

// InputIDs returns the sorted root input port IDs.
func (cm *Compiled) InputIDs() []string { return append([]string(nil), cm.inputIDs...) }

// OutputIDs returns the sorted root output port IDs.
func (cm *Compiled) OutputIDs() []string { return append([]string(nil), cm.outputIDs...) }
