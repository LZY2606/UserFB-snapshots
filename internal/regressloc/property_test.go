package regressloc

import (
	"math/rand"
	"reflect"
	"sort"
	"testing"
)

// randomDAG builds a DAG over ids "0".."n-1" where every parent has a smaller
// index, then attaches random verdicts. Seeds are fixed so failures reproduce.
func randomDAG(r *rand.Rand, n int) (map[string][]string, []string, []string, []string) {
	parents := map[string][]string{}
	ids := make([]string, n)
	for i := 0; i < n; i++ {
		name := string(rune('a' + i))
		ids[i] = name
		var ps []string
		for j := 0; j < i; j++ {
			// ~25% chance of each earlier node being a parent; at least one parent
			// when i>0 so most graphs are connected.
			if r.Intn(4) == 0 || (j == i-1 && len(ps) == 0) {
				ps = append(ps, ids[j])
			}
		}
		parents[name] = ps
	}
	var good, bad, skipped []string
	for _, id := range ids {
		switch r.Intn(4) {
		case 0:
			good = append(good, id)
		case 1:
			bad = append(bad, id)
		case 2:
			if r.Intn(3) == 0 {
				skipped = append(skipped, id)
			}
		}
	}
	// A node cannot be both good and bad; resolve collisions.
	for _, id := range bad {
		for _, g := range good {
			if g == id {
				good = removeID(good, id)
				break
			}
		}
	}
	for _, id := range skipped {
		for _, g := range good {
			if g == id {
				skipped = removeID(skipped, id)
				break
			}
		}
		for _, b := range bad {
			if b == id {
				skipped = removeID(skipped, id)
				break
			}
		}
	}
	return parents, good, bad, skipped
}

func removeID(list []string, id string) []string {
	out := list[:0]
	for _, x := range list {
		if x != id {
			out = append(out, x)
		}
	}
	return out
}

// consistentCompletions enumerates every monotone assignment compatible with
// the observed verdicts. It is deliberately separate from the structural path.
func consistentCompletions(g *Graph, facts *Facts) []map[string]bool {
	assigns := []map[string]bool{}
	for mask := 0; mask < 1<<uint(len(g.Nodes)); mask++ {
		a := map[string]bool{}
		for i, id := range g.Nodes {
			a[id] = (mask>>uint(i))&1 == 1
		}
		ok := true
		for id, v := range facts.Verdicts {
			if a[id] != (v == Fail) {
				ok = false
				break
			}
		}
		if !ok {
			continue
		}
		good, bad := map[string]bool{}, map[string]bool{}
		for _, id := range g.Nodes {
			if a[id] {
				for _, d := range g.DescendantClosure(id) {
					bad[d] = true
				}
				bad[id] = true
			} else {
				for _, an := range g.AncestorClosure(id) {
					good[an] = true
				}
				good[id] = true
			}
		}
		for id := range good {
			if bad[id] {
				ok = false
				break
			}
		}
		if ok {
			assigns = append(assigns, a)
		}
	}
	return assigns
}

func bruteCandidates(g *Graph, facts *Facts, assigns []map[string]bool) []string {
	scope := map[string]bool{}
	for id, v := range facts.Verdicts {
		if v != Fail {
			continue
		}
		for _, a := range g.AncestorClosure(id) {
			scope[a] = true
		}
	}
	union := map[string]bool{}
	for _, a := range assigns {
		for id := range scope {
			if !a[id] {
				continue
			}
			ok := true
			for _, p := range g.Parents[id] {
				if a[p] {
					ok = false
					break
				}
			}
			if ok {
				union[id] = true
			}
		}
	}
	out := make([]string, 0, len(union))
	for id := range union {
		out = append(out, id)
	}
	sort.Strings(out)
	return out
}

// TestStructuralMatchesExhaustive checks, over many small random graphs, that
// the closed-form candidate set equals the union over all consistent
// completions, and that both simulated branches and the recommendation agree
// with an exhaustive minimax computation.
func TestStructuralMatchesExhaustive(t *testing.T) {
	r := rand.New(rand.NewSource(20261205))
	for iter := 0; iter < 400; iter++ {
		n := 1 + r.Intn(6)
		parents, good, bad, skipped := randomDAG(r, n)
		g, err := NewGraph(parents)
		if err != nil {
			t.Fatalf("iter %d NewGraph: %v", iter, err)
		}
		facts, err := NewFacts(g, good, bad, skipped)
		if err != nil {
			t.Logf("iter %d facts rejected (%v), skipping", iter, err)
			continue
		}
		a := Analyze(g, facts)
		if !a.Consistent {
			// Conflict case: exhaustive enumeration should also find none.
			if got := consistentCompletions(g, facts); len(got) != 0 {
				t.Fatalf("iter %d: structural conflict but %d completions exist", iter, len(got))
			}
			continue
		}
		assigns := consistentCompletions(g, facts)
		if len(assigns) == 0 {
			t.Fatalf("iter %d: consistent analysis but no completion exists", iter)
		}
		want := bruteCandidates(g, facts, assigns)
		if !reflect.DeepEqual(a.Candidates, want) {
			t.Fatalf("iter %d: candidates %v != exhaustive %v\nparents=%v good=%v bad=%v skipped=%v",
				iter, a.Candidates, want, parents, good, bad, skipped)
		}

		// Recompute each eligible option exhaustively.
		bestNode := ""
		bestWorst, bestSum := 1<<30, 1<<30
		eligible := map[string]bool{}
		for _, id := range a.Eligible {
			eligible[id] = true
		}
		for _, opt := range a.Options {
			if !eligible[opt.Node] {
				continue
			}
			pf, ff := facts.Clone(), facts.Clone()
			pf.Verdicts[opt.Node] = Pass
			ff.Verdicts[opt.Node] = Fail
			passSets := consistentCompletions(g, pf)
			failSets := consistentCompletions(g, ff)
			passC := []string{}
			failC := []string{}
			if len(passSets) > 0 {
				passC = bruteCandidates(g, pf, passSets)
			}
			if len(failSets) > 0 {
				failC = bruteCandidates(g, ff, failSets)
			}
			if !reflect.DeepEqual(opt.Pass.Candidates, passC) || !reflect.DeepEqual(opt.Fail.Candidates, failC) {
				t.Fatalf("iter %d node %s: branch candidates structural (%v,%v) vs exhaustive (%v,%v)",
					iter, opt.Node, opt.Pass.Candidates, opt.Fail.Candidates, passC, failC)
			}
			passFeasible, failFeasible := len(passSets) > 0, len(failSets) > 0
			if opt.Pass.Feasible != passFeasible || opt.Fail.Feasible != failFeasible {
				t.Fatalf("iter %d node %s: feasibility structural (%v,%v) vs exhaustive (%v,%v)",
					iter, opt.Node, opt.Pass.Feasible, opt.Fail.Feasible, passFeasible, failFeasible)
			}
			if passFeasible && failFeasible && !reflect.DeepEqual(passC, failC) {
				worst := len(passC)
				if len(failC) > worst {
					worst = len(failC)
				}
				sum := len(passC) + len(failC)
				if worst < bestWorst || (worst == bestWorst && sum < bestSum) ||
					(worst == bestWorst && sum == bestSum && (bestNode == "" || opt.Node < bestNode)) {
					bestNode, bestWorst, bestSum = opt.Node, worst, sum
				}
			}
		}
		if bestNode == "" {
			if a.Recommendation != nil {
				t.Fatalf("iter %d: structural recommends %s but exhaustive found none\nparents=%v good=%v bad=%v skipped=%v candidates=%v",
					iter, a.Recommendation.Node, parents, good, bad, skipped, a.Candidates)
			}
		} else {
			if a.Recommendation == nil || a.Recommendation.Node != bestNode ||
				a.Recommendation.WorstSize != bestWorst || a.Recommendation.SumSize != bestSum {
				got := "nil"
				if a.Recommendation != nil {
					got = a.Recommendation.Node
				}
				t.Fatalf("iter %d: recommendation %s (%d/%d) != exhaustive %s (%d/%d)\nparents=%v good=%v bad=%v skipped=%v candidates=%v",
					iter, got, recWorst(a), recSum(a), bestNode, bestWorst, bestSum,
					parents, good, bad, skipped, a.Candidates)
			}
		}
	}
}

func recWorst(a Analysis) int {
	if a.Recommendation == nil {
		return -1
	}
	return a.Recommendation.WorstSize
}

func recSum(a Analysis) int {
	if a.Recommendation == nil {
		return -1
	}
	return a.Recommendation.SumSize
}
