package lr

import (
	"fmt"
	"sort"
	"strings"
)

// MaxStates bounds the canonical construction as required by the input
// contract. Grammars needing more states are reported as incomplete
// rather than silently truncated as if conflict free.
const MaxStates = 2000

// maxStates is indirected so in-package tests can exercise the
// incomplete-result plumbing without enumerating 2000 states.
var maxStates = MaxStates

type actionKind int

const (
	actShift actionKind = iota
	actReduce
	actAccept
)

// item is an LR(1) item: rule index, dot position and one lookahead
// terminal (EOF is represented by the EOF constant).
type item struct {
	rule int
	dot  int
	la   string
}

func (it item) key() string {
	return fmt.Sprintf("%d:%d:%s", it.rule, it.dot, it.la)
}

// state is one canonical LR(1) item set with its outgoing transitions.
type state struct {
	id    int
	items []item
	trans map[string]int
}

func itemSetKey(items []item) string {
	parts := make([]string, len(items))
	for i, it := range items {
		parts[i] = it.key()
	}
	return strings.Join(parts, "|")
}

func sortItems(items []item) []item {
	out := append([]item(nil), items...)
	sort.Slice(out, func(i, j int) bool {
		if out[i].rule != out[j].rule {
			return out[i].rule < out[j].rule
		}
		if out[i].dot != out[j].dot {
			return out[i].dot < out[j].dot
		}
		return out[i].la < out[j].la
	})
	return out
}

// closure extends items with the productions reachable through the
// symbol right after the dot, propagating FIRST(beta la) lookaheads.
// It is a fixed point so nullable chains (including indirect
// nullability and epsilon productions) converge.
func (gi *grammarIndex) closure(seed []item) []item {
	set := map[item]bool{}
	var work []item
	for _, it := range seed {
		if !set[it] {
			set[it] = true
			work = append(work, it)
		}
	}
	for len(work) > 0 {
		it := work[0]
		work = work[1:]
		r := gi.g.Rules[it.rule]
		if it.dot >= len(r.Rhs) {
			continue
		}
		b := r.Rhs[it.dot]
		if !gi.nonterminal[b] {
			continue
		}
		extra := map[string]bool{it.la: true}
		lookaheads := gi.firstOfWord(r.Rhs[it.dot+1:], extra)
		for _, j := range gi.rulesByLHS[b] {
			for la := range lookaheads {
				next := item{rule: j, dot: 0, la: la}
				if !set[next] {
					set[next] = true
					work = append(work, next)
				}
			}
		}
	}
	out := make([]item, 0, len(set))
	for it := range set {
		out = append(out, it)
	}
	return sortItems(out)
}

// gotoSet returns closure of the items advanced on symbol x.
func (gi *grammarIndex) gotoSet(items []item, x string) []item {
	var seed []item
	for _, it := range items {
		r := gi.g.Rules[it.rule]
		if it.dot < len(r.Rhs) && r.Rhs[it.dot] == x {
			seed = append(seed, item{rule: it.rule, dot: it.dot + 1, la: it.la})
		}
	}
	if len(seed) == 0 {
		return nil
	}
	return gi.closure(seed)
}

// coreKey is the LR(0) core identity: dot positions with lookaheads
// dropped, keeping only items with dot > 0, plus the augmented start
// item (which anchors the initial state even though its dot is at 0).
func (gi *grammarIndex) coreKey(items []item) string {
	var parts []string
	for _, it := range items {
		if it.dot > 0 || it.rule == gi.augRuleIndex {
			parts = append(parts, fmt.Sprintf("%d:%d", it.rule, it.dot))
		}
	}
	sort.Strings(parts)
	return strings.Join(parts, "|")
}

// machine holds the canonical LR(1) collection.
type machine struct {
	gi         *grammarIndex
	states     []*state
	keyToID    map[string]int
	incomplete bool
}

func (gi *grammarIndex) buildMachine() *machine {
	m := &machine{gi: gi, keyToID: map[string]int{}}
	root := gi.closure([]item{{rule: gi.augRuleIndex, dot: 0, la: EOF}})
	m.addState(root)
	for i := 0; i < len(m.states); i++ {
		s := m.states[i]
		symSet := map[string]bool{}
		for _, it := range s.items {
			r := gi.g.Rules[it.rule]
			if it.dot < len(r.Rhs) {
				symSet[r.Rhs[it.dot]] = true
			}
		}
		for _, x := range sortedStrings(symSet) {
			next := gi.gotoSet(s.items, x)
			if len(next) == 0 {
				continue
			}
			id, ok := m.keyToID[itemSetKey(next)]
			if !ok {
				if len(m.states) >= maxStates {
					m.incomplete = true
					continue
				}
				id = m.addState(next)
			}
			s.trans[x] = id
		}
	}
	return m
}

func (m *machine) addState(items []item) int {
	id := len(m.states)
	s := &state{id: id, items: items, trans: map[string]int{}}
	m.states = append(m.states, s)
	m.keyToID[itemSetKey(items)] = id
	return id
}
