package regressloc

import (
	"fmt"
	"sort"
)

// BruteForceCandidates enumerates every complete monotone assignment of the
// graph and unions the first-bad points. It exists only to independently
// verify the structural algorithm on tiny graphs (max 16 nodes); it must not
// be used on large graphs.
func BruteForceCandidates(g *Graph, facts *Facts) ([]string, error) {
	if len(g.Nodes) > 16 {
		return nil, fmt.Errorf("完整赋值枚举仅用于 ≤16 节点的独立验证，实际 %d 个节点", len(g.Nodes))
	}
	total := 1 << uint(len(g.Nodes))
	result := map[string]bool{}
	for mask := 0; mask < total; mask++ {
		assign := make(map[string]bool, len(g.Nodes)) // true = fail
		for i, id := range g.Nodes {
			assign[id] = (mask>>uint(i))&1 == 1
		}
		ok := true
		for id, v := range facts.Verdicts {
			if id == "" || v == Unknown {
				continue
			}
			if assign[id] != (v == Fail) {
				ok = false
				break
			}
		}
		if !ok {
			continue
		}
		// Monotone consistency: no node both in the pass-ancestor closure and
		// the fail-descendant closure.
		good := map[string]bool{}
		bad := map[string]bool{}
		for _, id := range g.Nodes {
			if assign[id] {
				for _, d := range g.DescendantClosure(id) {
					bad[d] = true
				}
			} else {
				for _, a := range g.AncestorClosure(id) {
					good[a] = true
				}
			}
		}
		for id := range good {
			if bad[id] {
				ok = false
				break
			}
		}
		if !ok {
			continue
		}
		scope := map[string]bool{}
		for id, v := range facts.Verdicts {
			if v != Fail {
				continue
			}
			for _, a := range g.AncestorClosure(id) {
				scope[a] = true
			}
		}
		for id := range scope {
			if !assign[id] {
				continue
			}
			parentsPass := true
			for _, p := range g.Parents[id] {
				if assign[p] {
					parentsPass = false
					break
				}
			}
			if parentsPass {
				result[id] = true
			}
		}
	}
	out := make([]string, 0, len(result))
	for id := range result {
		out = append(out, id)
	}
	sort.Strings(out)
	return out, nil
}
