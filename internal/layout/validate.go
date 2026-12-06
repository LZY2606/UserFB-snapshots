package layout

import (
	"fmt"
	"sort"
	"strings"
)

// Problem is one validation finding. Severity is "error" (blocks save) or
// "warning" (informational).
type Problem struct {
	Code     string `json:"code"`
	Severity string `json:"severity"`
	Message  string `json:"message"`
	StateID  string `json:"stateId,omitempty"`
	KeyID    string `json:"keyId,omitempty"`
	Layer    string `json:"layer,omitempty"`
}

// Validation is the full result returned by the service.
type Validation struct {
	OK       bool      `json:"ok"`
	Problems []Problem `json:"problems"`
}

func errf(code, format string, args ...any) Problem {
	return Problem{Code: code, Severity: "error", Message: fmt.Sprintf(format, args...)}
}

func warnf(code, format string, args ...any) Problem {
	return Problem{Code: code, Severity: "warning", Message: fmt.Sprintf(format, args...)}
}

func validLayer(l string) bool {
	return l == LayerBase || l == LayerShift
}

// Validate checks one layout against the editing rules. Any severity "error"
// makes OK false, and the editor refuses to save such a layout.
func Validate(l *Layout) Validation {
	v := Validation{OK: true}

	if l == nil {
		v.Problems = append(v.Problems, errf("nil-layout", "布局不存在"))
		v.OK = false
		return v
	}

	if l.Schema != 1 {
		v.Problems = append(v.Problems, errf("schema", "布局 schema 必须为 1，当前为 %d", l.Schema))
	}

	// Keys.
	seenKey := map[string]bool{}
	for i, k := range l.Keys {
		if strings.TrimSpace(k.ID) == "" {
			v.Problems = append(v.Problems, errf("key-id", "第 %d 个按键缺少 id", i+1))
			continue
		}
		if seenKey[k.ID] {
			v.Problems = append(v.Problems, errf("key-duplicate", "按键 id 重复：%s", k.ID))
		}
		seenKey[k.ID] = true
		if k.Base == "" {
			v.Problems = append(v.Problems, errf("key-base", "按键 %s 的基础层文本为空", k.ID))
		}
		if k.Kind != "" && k.Kind != "letter" && k.Kind != "dead" {
			v.Problems = append(v.Problems, errf("key-kind", "按键 %s 的类型无效：%s", k.ID, k.Kind))
		}
	}

	// States.
	if len(l.States) == 0 {
		v.Problems = append(v.Problems, errf("no-states", "布局没有任何状态"))
	}
	seenState := map[string]*State{}
	for i := range l.States {
		s := &l.States[i]
		if strings.TrimSpace(s.ID) == "" {
			v.Problems = append(v.Problems, errf("state-id", "第 %d 个状态缺少 id", i+1))
			continue
		}
		if seenState[s.ID] != nil {
			v.Problems = append(v.Problems, errf("state-duplicate", "状态 id 重复：%s", s.ID))
		}
		seenState[s.ID] = s
		if s.Kind != KindRoot && s.Kind != KindPrefix {
			v.Problems = append(v.Problems, errf("state-kind", "状态 %s 的类型无效：%s", s.ID, s.Kind))
		}
	}

	// Root state.
	root := l.State(l.RootState)
	if l.RootState == "" {
		v.Problems = append(v.Problems, errf("root-missing", "布局缺少根状态 rootState"))
	} else if root == nil {
		v.Problems = append(v.Problems, errf("root-missing", "根状态 %s 不存在", l.RootState))
	} else if root.Kind != KindRoot {
		v.Problems = append(v.Problems, errf("root-kind", "根状态 %s 的类型必须是 root", l.RootState))
	}
	rootCount := 0
	for _, s := range l.States {
		if s.Kind == KindRoot {
			rootCount++
		}
	}
	if rootCount > 1 {
		v.Problems = append(v.Problems, errf("root-multiple", "布局只能有一个根状态，实际有 %d 个", rootCount))
	}

	// Edges: references and duplicates.
	for i := range l.States {
		s := &l.States[i]
		seenEdge := map[string]bool{}
		for j := range s.Edges {
			e := &s.Edges[j]
			p := func(prob Problem) Problem {
				prob.StateID, prob.KeyID, prob.Layer = s.ID, e.Key, e.Layer
				return prob
			}
			if !validLayer(e.Layer) {
				v.Problems = append(v.Problems, p(errf("edge-layer", "状态 %s 的边使用了无效层 %q（只支持 base/shift）", s.ID, e.Layer)))
			}
			if _, ok := seenKey[e.Key]; !ok {
				v.Problems = append(v.Problems, p(errf("edge-key-unknown", "状态 %s 的边引用了不存在的按键 %s", s.ID, e.Key)))
			}
			if e.To == "" {
				v.Problems = append(v.Problems, p(errf("edge-target", "状态 %s 的边缺少目标状态", s.ID)))
			} else if _, ok := seenState[e.To]; !ok {
				v.Problems = append(v.Problems, p(errf("edge-target-unknown", "状态 %s 的边指向不存在的状态 %s", s.ID, e.To)))
			}
			// The same state may not hold two edges for the same key on the
			// same layer. base and shift are distinct physical inputs.
			ident := e.Key + "\x00" + e.Layer
			if seenEdge[ident] {
				v.Problems = append(v.Problems, p(errf("edge-duplicate", "状态 %s 中按键 %s（%s 层）有两条边，拒绝保存", s.ID, e.Key, e.Layer)))
			}
			seenEdge[ident] = true
		}
	}

	// Unreachable states: breadth-first over all edges from the root.
	if root != nil {
		reach := map[string]bool{}
		queue := []string{l.RootState}
		reach[l.RootState] = true
		for len(queue) > 0 {
			id := queue[0]
			queue = queue[1:]
			s := l.State(id)
			if s == nil {
				continue
			}
			for _, e := range s.Edges {
				if _, ok := seenState[e.To]; !ok {
					continue
				}
				if !reach[e.To] {
					reach[e.To] = true
					queue = append(queue, e.To)
				}
			}
		}
		unreachable := make([]string, 0)
		for _, s := range l.States {
			if s.ID != "" && !reach[s.ID] {
				unreachable = append(unreachable, s.ID)
			}
		}
		sort.Strings(unreachable)
		for _, id := range unreachable {
			v.Problems = append(v.Problems, Problem{
				Code: "state-unreachable", Severity: "error", StateID: id,
				Message: fmt.Sprintf("状态 %s 从根状态不可达", id),
			})
		}
	}

	// Cycles without any commit exit. A state has a commit exit when some edge
	// lands on the root state (committing that edge's text), or when its fallback
	// text is non-empty (an unmatched ordinary key prints the fallback and
	// replays at the root). Prefix-to-prefix edges never commit, whatever text
	// they carry — that text is only a pending preview. Build the graph of
	// prefix-to-prefix edges, then flag cycles that cannot reach an exit.
	if root != nil {
		for _, p := range deadPrefixCycles(l) {
			ids := append([]string(nil), p...)
			v.Problems = append(v.Problems, Problem{
				Code: "cycle-no-commit", Severity: "error", StateID: ids[0],
				Message: fmt.Sprintf("前缀状态环没有任何提交出口：%s", strings.Join(ids, " → ")),
			})
		}
	}

	for i := range v.Problems {
		if v.Problems[i].Severity == "error" {
			v.OK = false
			break
		}
	}
	return v
}

// deadPrefixCycles finds strongly connected components of the silent
// prefix-to-prefix graph that have no route to a commit exit.
func deadPrefixCycles(l *Layout) [][]string {
	states := map[string]*State{}
	for i := range l.States {
		if l.States[i].ID != "" {
			states[l.States[i].ID] = &l.States[i]
		}
	}

	// Nodes of the silent prefix graph, and exit-capable nodes.
	isPrefix := func(id string) bool {
		s, ok := states[id]
		return ok && s.Kind == KindPrefix
	}
	hasExit := map[string]bool{}
	for id, s := range states {
		if s.Kind != KindPrefix {
			continue
		}
		if s.Fallback != "" {
			hasExit[id] = true
		}
		for _, e := range s.Edges {
			if e.To != "" && states[e.To] != nil && states[e.To].Kind == KindRoot {
				hasExit[id] = true
			}
		}
	}

	// Prefix-to-prefix adjacency (all such edges continue the prefix).
	adj := map[string][]string{}
	for id, s := range states {
		if s.Kind != KindPrefix {
			continue
		}
		for _, e := range s.Edges {
			if !isPrefix(e.To) {
				continue
			}
			adj[id] = append(adj[id], e.To)
		}
	}

	// Can a prefix state reach a commit exit via silent prefix edges?
	canExit := map[string]bool{}
	changed := true
	for changed {
		changed = false
		for id := range states {
			if !isPrefix(id) || canExit[id] {
				continue
			}
			if hasExit[id] {
				canExit[id] = true
				changed = true
				continue
			}
			for _, to := range adj[id] {
				if canExit[to] {
					canExit[id] = true
					changed = true
					break
				}
			}
		}
	}

	// Tarjan SCC over silent edges between prefix nodes.
	index := 0
	idx := map[string]int{}
	low := map[string]int{}
	onStack := map[string]bool{}
	stack := []string{}
	var comps [][]string
	var strongConnect func(string)
	strongConnect = func(v string) {
		idx[v] = index
		low[v] = index
		index++
		stack = append(stack, v)
		onStack[v] = true
		for _, w := range adj[v] {
			if _, seen := idx[w]; !seen {
				strongConnect(w)
				if low[w] < low[v] {
					low[v] = low[w]
				}
			} else if onStack[w] && idx[w] < low[v] {
				low[v] = idx[w]
			}
		}
		if low[v] == idx[v] {
			comp := []string{}
			for {
				w := stack[len(stack)-1]
				stack = stack[:len(stack)-1]
				onStack[w] = false
				comp = append(comp, w)
				if w == v {
					break
				}
			}
			sort.Strings(comp)
			comps = append(comps, comp)
		}
	}
	ids := make([]string, 0, len(states))
	for id := range states {
		if isPrefix(id) {
			ids = append(ids, id)
		}
	}
	sort.Strings(ids)
	for _, id := range ids {
		if _, seen := idx[id]; !seen {
			strongConnect(id)
		}
	}

	out := [][]string{}
	for _, comp := range comps {
		cyclic := len(comp) > 1
		if !cyclic {
			for _, to := range adj[comp[0]] {
				if to == comp[0] {
					cyclic = true
					break
				}
			}
		}
		if !cyclic {
			continue
		}
		dead := true
		for _, id := range comp {
			if canExit[id] {
				dead = false
				break
			}
		}
		if dead {
			out = append(out, comp)
		}
	}
	return out
}
