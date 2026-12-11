package lr

import (
	"fmt"
	"sort"
)

// origin records where one LALR table entry came from: a canonical
// LR(1) state and the complete item (production + lookahead) that
// contributed the action.
type origin struct {
	stateID int
	item    item
}

type tableAction struct {
	kind    actionKind
	target  int // shift target (canonical id while building canonical table)
	ruleIdx int
	origins []origin
}

func actionKey(a tableAction) string {
	switch a.kind {
	case actShift:
		return fmt.Sprintf("s:%d", a.target)
	case actReduce:
		return fmt.Sprintf("r:%d", a.ruleIdx)
	default:
		return "acc"
	}
}

// tableCell keeps the candidate set explicitly. Nothing is resolved by
// precedence or by silently picking the first candidate.
type tableCell struct {
	actions map[string]*tableAction
}

func newCell() *tableCell { return &tableCell{actions: map[string]*tableAction{}} }

func (c *tableCell) add(a tableAction, o origin) {
	if ex, ok := c.actions[actionKey(a)]; ok {
		ex.origins = appendOrigin(ex.origins, o)
		return
	}
	a.origins = []origin{o}
	c.actions[actionKey(a)] = &a
}

func appendOrigin(list []origin, o origin) []origin {
	for _, x := range list {
		if x == o {
			return list
		}
	}
	return append(list, o)
}

type gotoEntry struct {
	symbol string
	target int
}

type lrTable struct {
	actionCells map[int]map[string]*tableCell // state -> terminal -> cell
	gotoTable   map[int]map[string]int        // state -> nonterminal -> target
}

func newLRTable() *lrTable {
	return &lrTable{
		actionCells: map[int]map[string]*tableCell{},
		gotoTable:   map[int]map[string]int{},
	}
}

func (t *lrTable) cell(state int, sym string) *tableCell {
	row, ok := t.actionCells[state]
	if !ok {
		row = map[string]*tableCell{}
		t.actionCells[state] = row
	}
	c, ok := row[sym]
	if !ok {
		c = newCell()
		row[sym] = c
	}
	return c
}

// pairConflict describes one unordered pair of competing actions.
type pairConflict struct {
	typ      string // "shift-reduce" | "reduce-reduce"
	inherent bool   // the pair co-existed in one canonical state's cell
	a, b     *tableAction
}

func (gi *grammarIndex) buildCanonicalTable(m *machine) *lrTable {
	t := newLRTable()
	for _, s := range m.states {
		for sym, target := range s.trans {
			if gi.terminal[sym] {
				t.cell(s.id, sym).add(tableAction{kind: actShift, target: target}, origin{stateID: s.id})
			} else {
				row := t.gotoTable[s.id]
				if row == nil {
					row = map[string]int{}
					t.gotoTable[s.id] = row
				}
				row[sym] = target
			}
		}
		for _, it := range s.items {
			r := gi.g.Rules[it.rule]
			if it.dot != len(r.Rhs) {
				continue
			}
			if it.rule == gi.augRuleIndex {
				t.cell(s.id, it.la).add(tableAction{kind: actAccept}, origin{stateID: s.id, item: it})
				continue
			}
			t.cell(s.id, it.la).add(tableAction{kind: actReduce, ruleIdx: it.rule}, origin{stateID: s.id, item: it})
		}
	}
	return t
}

func sortedIntKeys[V any](m map[int]V) []int {
	out := make([]int, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Ints(out)
	return out
}

func sortedStringKeys[V any](m map[string]V) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

// cellPairs enumerates unordered action pairs in a cell.
func cellPairs(c *tableCell) []pairConflict {
	var acts []*tableAction
	for _, k := range sortedStringKeys(c.actions) {
		acts = append(acts, c.actions[k])
	}
	var out []pairConflict
	for i := 0; i < len(acts); i++ {
		for j := i + 1; j < len(acts); j++ {
			typ := "reduce-reduce"
			if acts[i].kind == actShift || acts[j].kind == actShift {
				typ = "shift-reduce"
			}
			out = append(out, pairConflict{typ: typ, inherent: pairIsInherent(acts[i], acts[j]), a: acts[i], b: acts[j]})
		}
	}
	return out
}

// pairIsInherent implements the required classification rule: two
// competing actions form an inherent conflict if they ever co-exist in
// the same canonical LR(1) state's cell. Otherwise they only met after
// merging, so the conflict is merge-introduced. In a canonical table
// every cell's actions share that one state id and are thus inherent.
func pairIsInherent(a, b *tableAction) bool {
	left := map[int]bool{}
	for _, o := range a.origins {
		left[o.stateID] = true
	}
	for _, o := range b.origins {
		if left[o.stateID] {
			return true
		}
	}
	return false
}

// lalrResult is the merged table together with the merge grouping and
// full lookahead provenance.
type lalrResult struct {
	table       *lrTable
	groups      [][]int // merged id -> canonical state ids
	mergedItems map[int][]mergedItem
}

type mergedItem struct {
	ruleIdx    int
	dot        int
	lookaheads map[string][]origin // la -> contributing canonical states/items
}

// buildLALR merges canonical states sharing an LR(0) core and unions
// their action candidates, remapping every shift/goto target onto the
// merged numbering before anything is compared.
func (gi *grammarIndex) buildLALR(m *machine, canon *lrTable) *lalrResult {
	coreOrder := []string{}
	coreGroups := map[string][]int{}
	for _, s := range m.states {
		key := gi.coreKey(s.items)
		if _, ok := coreGroups[key]; !ok {
			coreOrder = append(coreOrder, key)
		}
		coreGroups[key] = append(coreGroups[key], s.id)
	}
	var groups [][]int
	for _, key := range coreOrder {
		ids := append([]int(nil), coreGroups[key]...)
		sort.Ints(ids)
		groups = append(groups, ids)
	}
	stateMerged := make([]int, len(m.states))
	for merged, ids := range groups {
		for _, sid := range ids {
			stateMerged[sid] = merged
		}
	}

	res := &lalrResult{
		table:       newLRTable(),
		groups:      groups,
		mergedItems: map[int][]mergedItem{},
	}

	// Merge item sets with per-lookahead provenance.
	for merged, ids := range groups {
		itemMap := map[string]*mergedItem{}
		for _, sid := range ids {
			for _, it := range m.states[sid].items {
				key := fmt.Sprintf("%d:%d", it.rule, it.dot)
				mi, ok := itemMap[key]
				if !ok {
					mi = &mergedItem{ruleIdx: it.rule, dot: it.dot, lookaheads: map[string][]origin{}}
					itemMap[key] = mi
				}
				mi.lookaheads[it.la] = appendOrigin(mi.lookaheads[it.la], origin{stateID: sid, item: it})
			}
		}
		keys := sortedStringKeys(itemMap)
		list := make([]mergedItem, 0, len(keys))
		for _, k := range keys {
			list = append(list, *itemMap[k])
		}
		res.mergedItems[merged] = list
	}

	// Union ACTION rows. Shift targets are remapped to merged states.
	for merged, ids := range groups {
		for _, sid := range ids {
			for _, sym := range sortedStringKeys(canon.actionCells[sid]) {
				cell := canon.actionCells[sid][sym]
				for _, k := range sortedStringKeys(cell.actions) {
					a := cell.actions[k]
					cp := *a
					if cp.kind == actShift {
						cp.target = stateMerged[cp.target]
					}
					for _, o := range a.origins {
						res.table.cell(merged, sym).add(cp, o)
					}
				}
			}
			row := canon.gotoTable[sid]
			for _, sym := range sortedStringKeys(row) {
				target := stateMerged[row[sym]]
				if ex, ok := res.table.gotoTable[merged]; ok {
					if prev, dup := ex[sym]; dup && prev != target {
						// LR(1) cores guarantee this cannot happen; keep
						// the guard so a construction bug is visible.
						panic(fmt.Sprintf("lalr goto disagreement on %s: %d vs %d", sym, prev, target))
					}
				}
				if res.table.gotoTable[merged] == nil {
					res.table.gotoTable[merged] = map[string]int{}
				}
				res.table.gotoTable[merged][sym] = target
			}
		}
	}
	return res
}
