package lr

import "testing"

// A single cell may contain both an inherent pair (two actions that
// co-existed in one canonical state) and a merge-only pair (actions
// that only meet after merging). Classification is per action pair.
func TestMixedInherentAndMergeOnlyCell(t *testing.T) {
	cell := newCell()
	// shift comes only from canonical state 1.
	sh := tableAction{kind: actShift, target: 7}
	cell.add(sh, origin{stateID: 1})
	// reduce rA comes from canonical states 1 and 2.
	ra := tableAction{kind: actReduce, ruleIdx: 0}
	cell.add(ra, origin{stateID: 1})
	cell.add(ra, origin{stateID: 2})
	// reduce rB comes only from canonical state 3.
	rb := tableAction{kind: actReduce, ruleIdx: 1}
	cell.add(rb, origin{stateID: 3})

	pairs := cellPairs(cell)
	if len(pairs) != 3 {
		t.Fatalf("three actions yield three pairs, got %d", len(pairs))
	}
	got := map[string]bool{}
	for _, p := range pairs {
		got[p.typ+"/inherent="+boolStr(p.inherent)] = true
	}
	// shift vs rA share canonical state 1 -> inherent shift/reduce.
	if !got["shift-reduce/inherent=true"] {
		t.Fatalf("missing inherent shift/reduce pair, got %v", got)
	}
	// rA vs rB share no canonical state (rA {1,2}, rB {3}) -> merge-only.
	if !got["reduce-reduce/inherent=false"] {
		t.Fatalf("missing merge-only reduce/reduce pair, got %v", got)
	}
	// shift vs rB likewise share no state -> merge-only shift/reduce.
	if !got["shift-reduce/inherent=false"] {
		t.Fatalf("missing merge-only shift/reduce pair, got %v", got)
	}
}

func boolStr(b bool) string {
	if b {
		return "true"
	}
	return "false"
}

// The canonical table always produces inherent conflicts because every
// action in one canonical cell carries that same state id.
func TestCanonicalCellAlwaysInherent(t *testing.T) {
	cell := newCell()
	cell.add(tableAction{kind: actShift, target: 2}, origin{stateID: 5})
	cell.add(tableAction{kind: actReduce, ruleIdx: 0}, origin{stateID: 5})
	for _, p := range cellPairs(cell) {
		if !p.inherent {
			t.Fatalf("canonical-cell pair must be inherent, got %+v", p)
		}
	}
}
