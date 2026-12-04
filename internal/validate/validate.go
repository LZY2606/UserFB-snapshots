// Package validate contains every structural rule a module version must
// satisfy before it is committed. The evaluator assumes all of these hold.
package validate

import (
	"fmt"
	"sort"
	"strings"

	"boolmod/internal/model"
)

// Store is the read-only view of already committed versions that validation
// needs. core.Store implements it.
type Store interface {
	Get(fullID string) (model.Version, bool)
}

// Problem is one rejected item. A commit or rebind may report several of them
// at once; nothing is applied until the whole list is empty.
type Problem struct {
	Code    string `json:"code"`
	Message string `json:"message"`
}

func (p Problem) Error() string { return p.Code + ": " + p.Message }

// Error aggregates all problems found in one pass.
type Error struct {
	Problems []Problem `json:"problems"`
}

func (e *Error) Error() string {
	parts := make([]string, len(e.Problems))
	for i, p := range e.Problems {
		parts[i] = p.Error()
	}
	return strings.Join(parts, "; ")
}

// MaxRootInputs bounds exhaustive truth-table enumeration (2^n vectors).
const MaxRootInputs = 12

// SplitFullID parses "moduleID@version".
func SplitFullID(full string) (string, int, bool) {
	at := strings.LastIndex(full, "@")
	if at <= 0 || at == len(full)-1 {
		return "", 0, false
	}
	v := 0
	for _, r := range full[at+1:] {
		if r < '0' || r > '9' {
			return "", 0, false
		}
		v = v*10 + int(r-'0')
	}
	return full[:at], v, true
}

type pinKind int

const (
	pinOutput pinKind = iota
	pinInput
)

type pinInfo struct {
	kind pinKind
	name string
}

// Check runs every structural rule against v using only already committed
// dependencies. It never mutates anything.
func Check(v model.Version, store Store) error {
	var probs []Problem
	add := func(code, format string, args ...any) {
		probs = append(probs, Problem{Code: code, Message: fmt.Sprintf(format, args...)})
	}

	// ---- ports -------------------------------------------------------------
	portDir := map[string]model.Direction{}
	seenPort := map[string]bool{}
	nInputs := 0
	for _, p := range v.Ports {
		if p.ID == "" {
			add("port.id.empty", "存在空 ID 的端口")
			continue
		}
		if seenPort[p.ID] {
			add("port.id.duplicate", "端口 ID 重复: %s", p.ID)
			continue
		}
		seenPort[p.ID] = true
		if p.Name == "" {
			add("port.name.empty", "端口 %s 缺少显示名", p.ID)
		}
		switch p.Dir {
		case model.DirIn:
			nInputs++
		case model.DirOut:
		default:
			add("port.dir.invalid", "端口 %s 方向非法: %q", p.ID, p.Dir)
		}
		portDir[p.ID] = p.Dir
	}
	if nInputs > MaxRootInputs {
		add("port.inputs.too_many", "输入端口 %d 个，超过上限 %d", nInputs, MaxRootInputs)
	}

	// ---- nodes -------------------------------------------------------------
	nodes := map[string]model.Node{}
	instancePins := map[string]map[string]pinInfo{} // nodeID -> pins
	for _, n := range v.Nodes {
		if n.ID == "" {
			add("node.id.empty", "存在空 ID 的节点")
			continue
		}
		if _, dup := nodes[n.ID]; dup {
			add("node.id.duplicate", "节点 ID 重复: %s", n.ID)
			continue
		}
		nodes[n.ID] = n
		switch n.Kind {
		case "gate":
			if !model.ValidGate(n.Gate) {
				add("gate.invalid", "节点 %s 的门类型非法: %q", n.ID, n.Gate)
				continue
			}
			pins := map[string]pinInfo{pinOut(n): {kind: pinOutput, name: "out"}}
			for i := 0; i < n.Gate.Arity(); i++ {
				pin := fmt.Sprintf("in%d", i+1)
				pins[pin] = pinInfo{kind: pinInput, name: pin}
			}
			instancePins[n.ID] = pins
		case "instance":
			modID, _, ok := SplitFullID(n.ModuleID)
			if !ok {
				add("instance.binding.invalid", "实例 %s 绑定标识非法: %q", n.ID, n.ModuleID)
				continue
			}
			dep, exists := store.Get(n.ModuleID)
			if !exists {
				add("instance.binding.missing", "实例 %s 绑定的版本不存在: %s", n.ID, n.ModuleID)
				continue
			}
			if dep.ModuleID != modID {
				add("instance.binding.invalid", "实例 %s 绑定标识与模块不一致: %s", n.ID, n.ModuleID)
				continue
			}
			pins := map[string]pinInfo{}
			for _, p := range dep.Ports {
				k := pinInput
				if p.Dir == model.DirOut {
					k = pinOutput
				}
				pins[p.ID] = pinInfo{kind: k, name: p.Name}
			}
			instancePins[n.ID] = pins
		default:
			add("node.kind.invalid", "节点 %s 类型非法: %q", n.ID, n.Kind)
		}
	}

	// ---- wires -------------------------------------------------------------
	type inputEndpoint struct{ node, port string }
	driverCount := map[inputEndpoint]int{}
	seenWire := map[model.Wire]bool{}
	// adjacency for the acyclicity check: edge driverNode -> consumerNode,
	// where "" is the module boundary.
	adj := map[string]map[string]bool{}
	addEdge := func(from, to string) {
		if adj[from] == nil {
			adj[from] = map[string]bool{}
		}
		adj[from][to] = true
	}

	resolveOutput := func(nodeID, port string) bool {
		if nodeID == "" {
			d, ok := portDir[port]
			return ok && d == model.DirIn // boundary input port is an internal source
		}
		pins, ok := instancePins[nodeID]
		if !ok {
			return false
		}
		p, ok := pins[port]
		return ok && p.kind == pinOutput
	}
	resolveInput := func(nodeID, port string) (pinInfo, bool) {
		if nodeID == "" {
			d, ok := portDir[port]
			if !ok || d != model.DirOut { // boundary output port is an internal sink
				return pinInfo{}, false
			}
			return pinInfo{kind: pinInput, name: port}, true
		}
		pins, ok := instancePins[nodeID]
		if !ok {
			return pinInfo{}, false
		}
		p, ok := pins[port]
		if !ok || p.kind != pinInput {
			return pinInfo{}, false
		}
		return p, true
	}

	for _, w := range v.Wires {
		if seenWire[w] {
			add("wire.duplicate", "重复连线: %s -> %s", ep(w.SrcNode, w.SrcPort), ep(w.DstNode, w.DstPort))
			continue
		}
		seenWire[w] = true
		if w.SrcNode != "" {
			if _, ok := nodes[w.SrcNode]; !ok {
				add("wire.source.node_missing", "连线源节点不存在: %s", w.SrcNode)
				continue
			}
		}
		if w.DstNode != "" {
			if _, ok := nodes[w.DstNode]; !ok {
				add("wire.sink.node_missing", "连线目标节点不存在: %s", w.DstNode)
				continue
			}
		}
		if !resolveOutput(w.SrcNode, w.SrcPort) {
			add("wire.source.invalid", "连线源不是输出端: %s", ep(w.SrcNode, w.SrcPort))
			continue
		}
		if _, ok := resolveInput(w.DstNode, w.DstPort); !ok {
			add("wire.sink.invalid", "连线目标不是输入端: %s", ep(w.DstNode, w.DstPort))
			continue
		}
		driverCount[inputEndpoint{w.DstNode, w.DstPort}]++
		// The module boundary ("") is a set of distinct port pins, not a node:
		// an edge ending there is a sink and one starting there is a source, so
		// boundary endpoints never participate in cycle detection.
		if w.SrcNode != "" && w.DstNode != "" {
			addEdge(w.SrcNode, w.DstNode)
		}
	}

	// every input endpoint must have exactly one driver (no implicit constants)
	for _, p := range v.Ports {
		if p.Dir == model.DirOut {
			if c := driverCount[inputEndpoint{"", p.ID}]; c == 0 {
				add("wire.output.undriven", "模块输出端口 %s 没有驱动", p.ID)
			} else if c > 1 {
				add("wire.output.multidrive", "模块输出端口 %s 有 %d 个驱动", p.ID, c)
			}
		}
	}
	for nodeID, pins := range instancePins {
		for port, p := range pins {
			if p.kind != pinInput {
				continue
			}
			switch c := driverCount[inputEndpoint{nodeID, port}]; {
			case c == 0:
				add("wire.input.dangling", "节点 %s 的输入 %s 悬空", nodeID, p.name)
			case c > 1:
				add("wire.input.multidrive", "节点 %s 的输入 %s 有 %d 个驱动", nodeID, p.name, c)
			}
		}
	}

	// ---- combinational cycle check (node level, boundary node is "") -------
	if cycle := findCycle(adj); cycle != nil {
		add("circuit.cycle", "组合环路: %s", strings.Join(cycle, " -> "))
	}

	if len(probs) > 0 {
		return &Error{Problems: probs}
	}
	return nil
}

func pinOut(n model.Node) string { return "out" }

func ep(node, port string) string {
	if node == "" {
		return "#" + port
	}
	return node + "." + port
}

// findCycle runs iterative DFS coloring and returns one cycle path if present.
func findCycle(adj map[string]map[string]bool) []string {
	const white, gray, black = 0, 1, 2
	color := map[string]int{}
	parent := map[string]string{}
	var nodes []string
	for n := range adj {
		nodes = append(nodes, n)
	}
	sort.Strings(nodes)
	for _, start := range nodes {
		if color[start] != white {
			continue
		}
		type frame struct {
			node string
			next int
		}
		stack := []frame{{start, 0}}
		color[start] = gray
	neighbors:
		for len(stack) > 0 {
			top := &stack[len(stack)-1]
			tos := append([]string(nil), keys(adj[top.node])...)
			sort.Strings(tos)
			for top.next < len(tos) {
				m := tos[top.next]
				top.next++
				switch color[m] {
				case white:
					color[m] = gray
					parent[m] = top.node
					stack = append(stack, frame{m, 0})
					continue neighbors
				case gray:
					// reconstruct m ... top.node -> m
					path := []string{m}
					cur := top.node
					for cur != m {
						path = append(path, cur)
						cur = parent[cur]
					}
					path = append(path, m)
					// reverse into walking order
					for i, j := 0, len(path)-1; i < j; i, j = i+1, j-1 {
						path[i], path[j] = path[j], path[i]
					}
					for i := range path {
						if path[i] == "" {
							path[i] = "#边界"
						}
					}
					return path
				}
			}
			color[top.node] = black
			stack = stack[:len(stack)-1]
		}
	}
	return nil
}

func keys(m map[string]bool) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	return out
}

// DependencyCycle checks the module-level dependency graph (every committed
// version contributes its instance edges; old versions stay reachable through
// existing bindings). It must run before recursive expansion.
func DependencyCycle(versions map[string]model.Version) []string {
	adj := map[string]map[string]bool{}
	for _, ver := range versions {
		for _, n := range ver.Nodes {
			if n.Kind != "instance" {
				continue
			}
			dep, _, ok := SplitFullID(n.ModuleID)
			if !ok {
				continue
			}
			if adj[ver.ModuleID] == nil {
				adj[ver.ModuleID] = map[string]bool{}
			}
			adj[ver.ModuleID][dep] = true
		}
	}
	return findCycle(adj)
}
