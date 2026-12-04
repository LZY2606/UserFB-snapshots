// Package main 实现死键布局的 Go 校验服务：
// 接收浏览器编辑器提交的有限状态表 JSON，执行结构与图论校验。
// 校验规则与 web/engine.mjs 的 validateLayout 保持同一套 code 与语义：
//   - duplicate-edge   相同 (from, layer, code) 两条边（error，拒绝保存）
//   - dangling-edge    边引用了不存在的状态 / 层（error）
//   - unreachable-state 从根状态不可达的状态（warning）
//   - dead-cycle       含环的 SCC 沿边闭包到不了任何 commit 边（error）
package main

import (
	"sort"
)

// Layout 是布局有限状态表的传输结构。
type Layout struct {
	Format string  `json:"format"`
	Name   string  `json:"name"`
	Layers []Layer `json:"layers"`
	States []State `json:"states"`
	Edges  []Edge  `json:"edges"`
}

type Layer struct {
	ID    string `json:"id"`
	Label string `json:"label"`
}

type State struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Root     bool   `json:"root"`
	Fallback string `json:"fallback"`
}

type Edge struct {
	ID     string `json:"id"`
	From   string `json:"from"`
	Layer  string `json:"layer"`
	Code   string `json:"code"`
	Kind   string `json:"kind"` // prefix | commit
	To     string `json:"to"`
	Output string `json:"output"`
}

// Finding 是一条校验发现。Severity 为 "error" 或 "warning"。
type Finding struct {
	Code     string         `json:"code"`
	Severity string         `json:"severity"`
	Message  string         `json:"message"`
	Extra    map[string]any `json:"extra,omitempty"`
}

// Report 是校验结果；Valid 仅在没有 error 级发现时为 true。
type Report struct {
	Valid    bool      `json:"valid"`
	Findings []Finding `json:"findings"`
}

func (r *Report) add(code, severity, message string, extra map[string]any) {
	r.Findings = append(r.Findings, Finding{Code: code, Severity: severity, Message: message, Extra: extra})
}

// ValidateLayout 对布局执行全部校验，永不返回 nil。
func ValidateLayout(l *Layout) *Report {
	r := &Report{Findings: []Finding{}}
	if l == nil {
		r.add("bad-layout", "error", "布局数据不是合法对象", nil)
		r.Valid = false
		return r
	}

	stateIDs := map[string]bool{}
	for _, s := range l.States {
		if s.ID == "" {
			r.add("state-missing-id", "error", "存在没有 id 的状态", nil)
			continue
		}
		if stateIDs[s.ID] {
			r.add("duplicate-state-id", "error", "状态 id 重复："+s.ID, map[string]any{"stateId": s.ID})
		}
		stateIDs[s.ID] = true
	}

	rootID := "root"
	rootCount := 0
	for _, s := range l.States {
		if s.Root {
			rootCount++
			rootID = s.ID
		}
	}
	if rootCount == 0 {
		r.add("missing-root", "error", "缺少根状态（需要恰好一个 root:true 的状态）", nil)
	}
	if rootCount > 1 {
		r.add("multiple-roots", "error", "存在多个根状态，只能有一个", map[string]any{"count": rootCount})
	}

	layerIDs := map[string]bool{}
	for _, ly := range l.Layers {
		if ly.ID != "" {
			layerIDs[ly.ID] = true
		}
	}
	if !layerIDs["default"] {
		r.add("missing-layer", "error", "缺少 default（默认层）定义", nil)
	}
	if !layerIDs["shift"] {
		r.add("missing-layer", "error", "缺少 shift（Shift 层）定义", nil)
	}

	// 边索引与图结构。
	type edgeKey struct{ from, layer, code string }
	seen := map[edgeKey]string{} // 键 -> 第一条边 id
	outEdges := map[string][]Edge{}
	graphAdj := map[string][]string{}

	for _, e := range l.Edges {
		if e.ID == "" {
			r.add("edge-missing-id", "error", "边缺少 id", map[string]any{"edgeId": e.ID})
		}
		if !stateIDs[e.From] {
			r.add("dangling-edge", "error", "边 "+orDash(e.ID)+" 的来源状态不存在："+e.From,
				map[string]any{"edgeId": e.ID, "stateId": e.From})
		}
		if !stateIDs[e.To] {
			r.add("dangling-edge", "error", "边 "+orDash(e.ID)+" 的目标状态不存在："+e.To,
				map[string]any{"edgeId": e.ID, "stateId": e.To})
		}
		if !layerIDs[e.Layer] {
			r.add("bad-layer", "error", "边 "+orDash(e.ID)+" 使用了未定义的层："+e.Layer,
				map[string]any{"edgeId": e.ID, "layer": e.Layer})
		}
		if e.Code == "" {
			r.add("bad-key", "error", "边 "+orDash(e.ID)+" 缺少按键 code", map[string]any{"edgeId": e.ID})
		}
		if e.Kind != "prefix" && e.Kind != "commit" {
			r.add("bad-kind", "error", "边 "+orDash(e.ID)+" 的类型必须是 prefix 或 commit",
				map[string]any{"edgeId": e.ID})
		}
		if e.Kind == "commit" && e.Output == "" {
			r.add("commit-no-output", "error", "提交边 "+orDash(e.ID)+" 缺少 output 字符串",
				map[string]any{"edgeId": e.ID})
		}

		if e.From != "" && e.Layer != "" && e.Code != "" {
			k := edgeKey{e.From, e.Layer, e.Code}
			if prior, ok := seen[k]; ok {
				r.add("duplicate-edge", "error",
					"相同状态同键存在两条边：状态「"+e.From+"」/ 层「"+e.Layer+"」/ 键「"+e.Code+
						"」同时有 "+prior+" 与 "+e.ID+"，拒绝保存",
					map[string]any{
						"edgeId": e.ID, "otherEdgeId": prior, "stateId": e.From,
						"layer": e.Layer, "keyCode": e.Code,
					})
			} else {
				seen[k] = e.ID
			}
		}

		if stateIDs[e.From] {
			outEdges[e.From] = append(outEdges[e.From], e)
			if stateIDs[e.To] && !contains(graphAdj[e.From], e.To) {
				graphAdj[e.From] = append(graphAdj[e.From], e.To)
			}
		}
	}

	// 可达性 BFS。
	if stateIDs[rootID] {
		reachable := map[string]bool{rootID: true}
		queue := []string{rootID}
		for len(queue) > 0 {
			id := queue[0]
			queue = queue[1:]
			for _, e := range outEdges[id] {
				if stateIDs[e.To] && !reachable[e.To] {
					reachable[e.To] = true
					queue = append(queue, e.To)
				}
			}
		}
		for _, s := range l.States {
			if s.ID != "" && !reachable[s.ID] {
				name := s.Name
				if name == "" {
					name = s.ID
				}
				r.add("unreachable-state", "warning",
					"状态「"+name+"」("+s.ID+") 从根状态不可达，任何操作都到不了它",
					map[string]any{"stateId": s.ID})
			}
		}

		// 死环检测：Tarjan SCC，含环 SCC 若无法沿边闭包到达 commit 边则报错。
		nodes := make([]string, 0, len(stateIDs))
		for id := range stateIDs {
			nodes = append(nodes, id)
		}
		sort.Strings(nodes)
		for _, comp := range tarjanSCC(nodes, graphAdj) {
			cyclic := len(comp) > 1
			if len(comp) == 1 && contains(graphAdj[comp[0]], comp[0]) {
				cyclic = true
			}
			if !cyclic {
				continue
			}
			seenStates := map[string]bool{}
			for _, id := range comp {
				seenStates[id] = true
			}
			q := append([]string{}, comp...)
			hasCommitExit := false
			for len(q) > 0 && !hasCommitExit {
				id := q[0]
				q = q[1:]
				for _, e := range outEdges[id] {
					if e.Kind == "commit" {
						hasCommitExit = true
						break
					}
					if stateIDs[e.To] && !seenStates[e.To] {
						seenStates[e.To] = true
						q = append(q, e.To)
					}
				}
			}
			if !hasCommitExit {
				cycle := append([]string{}, comp...)
				sort.Strings(cycle)
				r.add("dead-cycle", "error",
					"检测到没有任何提交出口的环（状态："+joinArrow(comp)+"）：环内所有路径都只能继续前缀，永远无法提交字符串",
					map[string]any{"cycleStates": cycle})
			}
		}
	}

	r.Valid = true
	for _, f := range r.Findings {
		if f.Severity == "error" {
			r.Valid = false
			break
		}
	}
	return r
}

func orDash(s string) string {
	if s == "" {
		return "?"
	}
	return s
}

func contains(xs []string, v string) bool {
	for _, x := range xs {
		if x == v {
			return true
		}
	}
	return false
}

func joinArrow(xs []string) string {
	out := ""
	for i, x := range xs {
		if i > 0 {
			out += " → "
		}
		out += x
	}
	return out
}

// tarjanSCC 返回强连通分量列表（递归实现；布局规模很小）。
func tarjanSCC(nodes []string, adj map[string][]string) [][]string {
	index := map[string]int{}
	low := map[string]int{}
	onStack := map[string]bool{}
	stack := []string{}
	next := 0
	sccs := [][]string{}

	var visit func(v string)
	visit = func(v string) {
		index[v] = next
		low[v] = next
		next++
		stack = append(stack, v)
		onStack[v] = true

		for _, w := range adj[v] {
			if _, ok := index[w]; !ok {
				visit(w)
				if low[w] < low[v] {
					low[v] = low[w]
				}
			} else if onStack[w] {
				if index[w] < low[v] {
					low[v] = index[w]
				}
			}
		}

		if low[v] == index[v] {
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
			sccs = append(sccs, comp)
		}
	}

	for _, n := range nodes {
		if _, ok := index[n]; !ok {
			visit(n)
		}
	}
	return sccs
}
