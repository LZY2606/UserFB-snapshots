package eval

import (
	"strings"

	"boolmod/internal/model"
)

// BuildTrace reconstructs why one root output took its value during an Eval,
// using only the frames that evaluation produced and the compiled wire map.
// The tree is independent of any editor layout.
func BuildTrace(cm *Compiled, frames []*Frame, rootOutput string) *TraceNode {
	byPath := map[string]*Frame{}
	for _, f := range frames {
		byPath[pathKey(f.Path)] = f
	}
	return buildPin(cm, byPath, nil, rootOutput)
}

func pathKey(path []string) string { return strings.Join(path, "/") }

func buildPin(cm *Compiled, frames map[string]*Frame, path []string, pin string) *TraceNode {
	if path == nil {
		path = []string{}
	}
	fr := frames[pathKey(path)]
	val := false
	if fr != nil {
		val = fr.Values[pin]
	}

	// Bare key: a module port.
	if !strings.Contains(pin, ".") {
		name := pin
		if p, ok := cm.v.PortByID(pin); ok {
			name = p.Name
		}
		kind := "input"
		isOutput := false
		if d, ok := cm.v.PortByID(pin); ok && d.Dir == model.DirOut {
			kind = "port"
			isOutput = true
		}
		tn := &TraceNode{
			Path: append([]string(nil), path...), Pin: pin,
			Label: label("端口", name, pin), Kind: kind, Value: val,
		}
		// A module output port is driven by an interior pin: expand it.
		if isOutput {
			if src, ok := cm.driver[pin]; ok {
				tn.Children = append(tn.Children, buildPin(cm, frames, path, src))
			}
		}
		return tn
	}

	dot := strings.IndexByte(pin, '.')
	nodeID, subPin := pin[:dot], pin[dot+1:]

	if g, ok := cm.gateByID(nodeID); ok {
		if subPin == "out" {
			tn := &TraceNode{
				Path: append([]string(nil), path...), Pin: pin,
				Label: label("门", string(g.gate), nodeID), Kind: "gate",
				Gate: g.gate, Value: val,
			}
			for _, inKey := range g.in {
				if src, ok := cm.driver[inKey]; ok {
					tn.Children = append(tn.Children, buildPin(cm, frames, path, src))
				}
			}
			return tn
		}
		// gate input pin: follow its driver
		if src, ok := cm.driver[pin]; ok {
			return buildPin(cm, frames, path, src)
		}
		return &TraceNode{Path: append([]string(nil), path...), Pin: pin, Label: pin, Kind: "gate", Value: val}
	}

	if in, ok := cm.instByID(nodeID); ok {
		childPath := append(append([]string{}, path...), nodeID)
		if _, isOut := in.outMap[subPin]; isOut {
			// The node's own path includes the instance ID so UI expansion can
			// show the hierarchical instance location directly.
			tn := &TraceNode{
				Path: childPath, Pin: pin,
				Label: label("实例", in.fullID, nodeID), Kind: "instance", Value: val,
			}
			// descend into the submodule frame
			subCM := cm.sub[nodeID]
			if subCM != nil {
				tn.Children = append(tn.Children, buildPin(subCM, frames, childPath, subPin))
			}
			return tn
		}
		// instance input pin: follow the local wire driving it
		if src, ok := cm.driver[pin]; ok {
			return buildPin(cm, frames, path, src)
		}
		return &TraceNode{Path: append([]string(nil), path...), Pin: pin, Label: pin, Kind: "instance", Value: val}
	}

	return &TraceNode{Path: append([]string(nil), path...), Pin: pin, Label: pin, Value: val}
}

func (cm *Compiled) gateByID(id string) (gateNode, bool) {
	for _, g := range cm.gates {
		if g.id == id {
			return g, true
		}
	}
	return gateNode{}, false
}

func (cm *Compiled) instByID(id string) (instNode, bool) {
	for _, in := range cm.insts {
		if in.id == id {
			return in, true
		}
	}
	return instNode{}, false
}

func label(kind, name, id string) string {
	if name == id || name == "" {
		return kind + " " + id
	}
	return kind + " " + name + " (" + id + ")"
}
