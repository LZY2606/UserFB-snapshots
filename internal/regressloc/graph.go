package regressloc

import (
	"fmt"
	"sort"
)

// Graph is a validated commit DAG. Parents maps every node to its direct
// parents (older commits). Nodes is sorted so every result is deterministic.
type Graph struct {
	Parents  map[string][]string
	Nodes    []string
	children map[string][]string
}

// NewGraph normalizes and validates a parent map. Every referenced parent must
// exist and the graph must be acyclic. Duplicate parent edges are collapsed.
func NewGraph(raw map[string][]string) (*Graph, error) {
	if raw == nil {
		raw = map[string][]string{}
	}
	nodes := make([]string, 0, len(raw))
	for id := range raw {
		if id == "" {
			return nil, fmt.Errorf("节点 ID 不能为空")
		}
		nodes = append(nodes, id)
	}
	sort.Strings(nodes)

	parents := make(map[string][]string, len(nodes))
	for _, id := range nodes {
		seen := make(map[string]bool, len(raw[id]))
		ps := make([]string, 0, len(raw[id]))
		for _, p := range raw[id] {
			if p == "" {
				return nil, fmt.Errorf("节点 %q 含空父节点", id)
			}
			if _, ok := raw[p]; !ok {
				return nil, fmt.Errorf("节点 %q 的父节点 %q 不存在于图中", id, p)
			}
			if seen[p] {
				continue
			}
			seen[p] = true
			ps = append(ps, p)
		}
		sort.Strings(ps)
		if ps == nil {
			ps = []string{}
		}
		parents[id] = ps
	}

	children := make(map[string][]string, len(nodes))
	indeg := make(map[string]int, len(nodes))
	for _, id := range nodes {
		indeg[id] = len(parents[id])
		for _, p := range parents[id] {
			children[p] = append(children[p], id)
		}
	}
	for _, id := range nodes {
		sort.Strings(children[id])
	}

	queue := make([]string, 0, len(nodes))
	for _, id := range nodes {
		if indeg[id] == 0 {
			queue = append(queue, id)
		}
	}
	processed := 0
	for len(queue) > 0 {
		id := queue[0]
		queue = queue[1:]
		processed++
		for _, child := range children[id] {
			indeg[child]--
			if indeg[child] == 0 {
				queue = append(queue, child)
			}
		}
	}
	if processed != len(nodes) {
		return nil, fmt.Errorf("父边存在环，提交图必须是 DAG")
	}

	return &Graph{Parents: parents, Nodes: nodes, children: children}, nil
}

// Has reports whether id exists in the graph.
func (g *Graph) Has(id string) bool {
	_, ok := g.Parents[id]
	return ok
}

// Ancestors returns every ancestor of id, excluding id itself, sorted.
func (g *Graph) Ancestors(id string) []string {
	return g.walk(id, g.Parents)
}

// Descendants returns every descendant of id, excluding id itself, sorted.
func (g *Graph) Descendants(id string) []string {
	return g.walk(id, g.children)
}

// AncestorClosure returns ancestors plus id itself, sorted.
func (g *Graph) AncestorClosure(id string) []string {
	return sortedWithSelf(g.Ancestors(id), id)
}

// DescendantClosure returns descendants plus id itself, sorted.
func (g *Graph) DescendantClosure(id string) []string {
	return sortedWithSelf(g.Descendants(id), id)
}

func (g *Graph) walk(id string, edge map[string][]string) []string {
	seen := map[string]bool{id: true}
	stack := append([]string(nil), edge[id]...)
	var out []string
	for len(stack) > 0 {
		n := len(stack) - 1
		cur := stack[n]
		stack = stack[:n]
		if seen[cur] {
			continue
		}
		seen[cur] = true
		out = append(out, cur)
		stack = append(stack, edge[cur]...)
	}
	sort.Strings(out)
	return out
}

func sortedWithSelf(items []string, self string) []string {
	out := append([]string(nil), items...)
	out = append(out, self)
	sort.Strings(out)
	return out
}

// Path returns a shortest directed path from from to to along child edges.
// It returns nil when no such path exists. Ties are broken lexicographically.
func (g *Graph) Path(from, to string) []string {
	if !g.Has(from) || !g.Has(to) {
		return nil
	}
	if from == to {
		return []string{from}
	}
	type visit struct {
		node string
		path []string
	}
	queue := []visit{{node: from, path: []string{from}}}
	seen := map[string]bool{from: true}
	for len(queue) > 0 {
		cur := queue[0]
		queue = queue[1:]
		for _, next := range g.children[cur.node] {
			if seen[next] {
				continue
			}
			p := append(append([]string(nil), cur.path...), next)
			if next == to {
				return p
			}
			seen[next] = true
			queue = append(queue, visit{node: next, path: p})
		}
	}
	return nil
}

// IsAncestor reports whether ancestor lies on a parent path of node.
func (g *Graph) IsAncestor(ancestor, node string) bool {
	if ancestor == node {
		return true
	}
	return g.Path(ancestor, node) != nil
}
