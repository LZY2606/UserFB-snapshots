// Package lr constructs canonical LR(1) item sets and LALR(1) tables.
//
// Item identity is (rule id, dot position, lookahead) as required by the
// input contract; a state is the sorted set of those items. The LR(0) core
// drops lookaheads, keeps only items with the dot not at the far left, and
// additionally retains the augmented start item.
//
// ACTION cells keep the full candidate set. A conflict pair is "canonical"
// when the two actions coexisted in one contributing LR(1) state, and
// "merge" when they only meet after LR(0)-core merging. Nothing is resolved
// by default precedence.
package lr

import (
	"fmt"
	"sort"
	"strings"

	"lralr/internal/grammar"
)

// StateLimit caps the canonical collection, per the input contract.
const StateLimit = 2000

// AugmentedRuleID is the synthetic id of the S' -> S production.
const AugmentedRuleID = "$accept"

// Item is one LR(1) item. Rule is an index into Analysis.Rules.
type Item struct {
	Rule      int
	Dot       int
	Lookahead string
}

type itemKey struct {
	ruleID string
	dot    int
	la     string
}

// Action is one candidate inside an ACTION cell.
type Action struct {
	// Kind is "shift", "reduce" or "accept".
	Kind string `json:"kind"`
	// State is the shift target, numbered within the table that owns the cell.
	State int `json:"state,omitempty"`
	// Rule is the reduce rule index; RuleID is its stable production id.
	Rule   int    `json:"rule,omitempty"`
	RuleID string `json:"ruleId,omitempty"`
	// Contributors are the canonical LR(1) state ids that supplied this action.
	Contributors []int `json:"contributors"`
}

// ActionRef describes one side of a conflict pair.
type ActionRef struct {
	Kind   string `json:"kind"`
	State  int    `json:"state,omitempty"`
	Rule   int    `json:"rule,omitempty"`
	RuleID string `json:"ruleId,omitempty"`
}

// Conflict is one pair of competing actions inside a cell.
type Conflict struct {
	// State is the state number within the table that owns the cell.
	State int `json:"state"`
	// Lookahead is the terminal column of the conflicting cell.
	Lookahead string `json:"lookahead"`
	// Type is "shift-reduce", "reduce-reduce", "accept-reduce" or "shift-shift".
	Type string `json:"type"`
	// Scope is "canonical" when the pair coexisted in an LR(1) state,
	// and "merge" when it only appears after LALR core merging.
	Scope string    `json:"scope"`
	Left  ActionRef `json:"left"`
	Right ActionRef `json:"right"`
	// SharedStates is the intersection of the two actions' contributors.
	SharedStates []int `json:"sharedStates"`
}

// LookaheadOrigin traces a merged lookahead back to canonical states.
type LookaheadOrigin struct {
	Terminal string `json:"terminal"`
	States   []int  `json:"states"`
}

// ItemView is a state item in the JSON output.
type ItemView struct {
	Rule      int    `json:"rule"`
	RuleID    string `json:"ruleId"`
	Dot       int    `json:"dot"`
	Lookahead string `json:"lookahead,omitempty"`
	// Origins is populated only for LALR states: each lookahead and the
	// canonical LR(1) states in which the concrete item appeared.
	Origins []LookaheadOrigin `json:"origins,omitempty"`
}

// StateView is one parser state in the JSON output.
type StateView struct {
	ID int `json:"id"`
	// Sig is the full item-set identity; CoreID is the LR(0)-core identity.
	// Both are content hashes, independent of state numbering.
	CoreID string `json:"coreId"`
	Sig    string `json:"sig"`
	// CanonicalIDs lists the LR(1) states merged into this LALR state.
	CanonicalIDs []int      `json:"canonicalIds,omitempty"`
	Items        []ItemView `json:"items"`
	// Transitions maps a grammar symbol to a state id in the same table.
	Transitions map[string]int      `json:"transitions"`
	Actions     map[string][]Action `json:"actions"`
	Gotos       map[string]int      `json:"gotos"`
	Conflicts   []Conflict          `json:"conflicts"`
}

// RuleInfo describes one production, including the augmented start rule.
type RuleInfo struct {
	Index     int      `json:"index"`
	ID        string   `json:"id"`
	LHS       string   `json:"lhs"`
	Rhs       []string `json:"rhs"`
	Augmented bool     `json:"augmented"`
}

// SymbolInfo exposes declaration order, nullable symbols and FIRST sets.
type SymbolInfo struct {
	Terminals    []string            `json:"terminals"`
	Nonterminals []string            `json:"nonterminals"`
	EOF          string              `json:"eof"`
	Start        string              `json:"start"`
	Nullable     []string            `json:"nullable"`
	First        map[string][]string `json:"first"`
}

// Table is one complete ACTION/GOTO construction.
type Table struct {
	Kind      string        `json:"kind"` // "lr1" or "lalr"
	States    []StateView   `json:"states"`
	Conflicts []Conflict    `json:"conflicts"`
	Counts    ConflictCount `json:"counts"`
}

// ConflictCount breaks conflicts down by type and scope.
type ConflictCount struct {
	CanonicalShiftReduce  int `json:"canonicalShiftReduce"`
	CanonicalReduceReduce int `json:"canonicalReduceReduce"`
	MergeShiftReduce      int `json:"mergeShiftReduce"`
	MergeReduceReduce     int `json:"mergeReduceReduce"`
	Other                 int `json:"other"`
}

// Analysis is the full result returned to clients.
type Analysis struct {
	Incomplete bool       `json:"incomplete"`
	Limit      int        `json:"limit"`
	Warning    string     `json:"warning,omitempty"`
	Symbols    SymbolInfo `json:"symbols"`
	Rules      []RuleInfo `json:"rules"`
	AugRule    int        `json:"augRule"`
	Canonical  *Table     `json:"canonical"`
	LALR       *Table     `json:"lalr"`
}

type engine struct {
	g        *grammar.Grammar
	augStart string
	augRule  int
	rules    []RuleInfo // index 0..n-1 originals, index n the augmented rule
}

type canonState struct {
	id    int
	items []Item
	trans map[string]int
}

// Build runs the whole construction for a validated grammar.
func Build(g *grammar.Grammar) (*Analysis, error) {
	augStart := uniqueAugmentedName(g)
	augRule := len(g.Rules)
	e := &engine{g: g, augStart: augStart, augRule: augRule}
	e.rules = make([]RuleInfo, 0, augRule+1)
	for i, r := range g.Rules {
		e.rules = append(e.rules, RuleInfo{Index: i, ID: r.ID, LHS: r.LHS, Rhs: append([]string(nil), r.Rhs...)})
	}
	e.rules = append(e.rules, RuleInfo{
		Index: augRule, ID: AugmentedRuleID, LHS: augStart,
		Rhs: []string{g.Start}, Augmented: true,
	})

	an := &Analysis{Limit: StateLimit, AugRule: augRule}
	an.Symbols = e.symbolInfo()
	an.Rules = e.rules

	states, incomplete, err := e.canonicalCollection()
	if err != nil {
		return nil, err
	}
	an.Incomplete = incomplete
	if incomplete {
		an.Warning = fmt.Sprintf(
			"状态数达到上限 %d，构表提前终止；以下结果只是已完成部分，不能据此宣称无冲突或 LR(1)/LALR 等价",
			StateLimit)
	}
	an.Canonical = e.canonicalTable(states)
	an.LALR = e.lalrTable(states)
	return an, nil
}

func uniqueAugmentedName(g *grammar.Grammar) string {
	name := "$start"
	for g.IsTerminal(name) || g.IsNonterminal(name) || name == grammar.EOF {
		name = name + "'"
	}
	return name
}

func (e *engine) rule(idx int) RuleInfo { return e.rules[idx] }

func (e *engine) isNT(sym string) bool {
	return sym == e.augStart || e.g.IsNonterminal(sym)
}

func (e *engine) rulesFor(nt string) []int {
	if nt == e.augStart {
		return []int{e.augRule}
	}
	return e.g.RulesFor(nt)
}

func (e *engine) symbolInfo() SymbolInfo {
	terms, nts := e.g.SortedSymbols()
	info := SymbolInfo{
		Terminals:    append(terms, grammar.EOF),
		Nonterminals: nts,
		EOF:          grammar.EOF,
		Start:        e.g.Start,
		Nullable:     []string{},
		First:        map[string][]string{},
	}
	for _, nt := range e.g.Nonterminals {
		if e.g.Nullable(nt) {
			info.Nullable = append(info.Nullable, nt)
		}
		set := e.g.FirstSet(nt)
		list := make([]string, 0, len(set))
		for t := range set {
			list = append(list, t)
		}
		sort.Strings(list)
		info.First[nt] = list
	}
	sort.Strings(info.Nullable)
	return info
}

// ---------- closure / goto / item identities ----------

func (e *engine) itemKeyOf(it Item) itemKey {
	return itemKey{ruleID: e.rules[it.Rule].ID, dot: it.Dot, la: it.Lookahead}
}

func (e *engine) stateSig(items []Item) string {
	keys := make([]string, len(items))
	for i, it := range items {
		k := e.itemKeyOf(it)
		keys[i] = fmt.Sprintf("%s:%d:%s", k.ruleID, k.dot, k.la)
	}
	sort.Strings(keys)
	return strings.Join(keys, "|")
}

// coreSig builds the LR(0) core identity: dot>0 items plus the augmented
// start item, lookaheads discarded.
func (e *engine) coreSig(items []Item) string {
	var keys []string
	for _, it := range items {
		if it.Dot == 0 && it.Rule != e.augRule {
			continue
		}
		keys = append(keys, fmt.Sprintf("%s:%d", e.rules[it.Rule].ID, it.Dot))
	}
	sort.Strings(keys)
	return strings.Join(keys, "|")
}

func sortItems(items []Item) {
	sort.Slice(items, func(i, j int) bool {
		a, b := items[i], items[j]
		if a.Rule != b.Rule {
			return a.Rule < b.Rule
		}
		if a.Dot != b.Dot {
			return a.Dot < b.Dot
		}
		return a.Lookahead < b.Lookahead
	})
}

// closure extends kernel items with all implied productions. The worklist
// fixed point handles epsilon productions, indirect nullability and left
// recursion uniformly: an item already in the set is never re-added.
func (e *engine) closure(kernel []Item) []Item {
	set := map[Item]struct{}{}
	var worklist []Item
	add := func(it Item) {
		if _, ok := set[it]; ok {
			return
		}
		set[it] = struct{}{}
		worklist = append(worklist, it)
	}
	for _, it := range kernel {
		add(it)
	}
	for len(worklist) > 0 {
		it := worklist[0]
		worklist = worklist[1:]
		r := e.rules[it.Rule]
		if it.Dot >= len(r.Rhs) {
			continue
		}
		sym := r.Rhs[it.Dot]
		if !e.isNT(sym) {
			continue
		}
		beta := r.Rhs[it.Dot+1:]
		first := e.g.FirstOfSeq(beta, map[string]bool{it.Lookahead: true})
		for _, ruleIdx := range e.rulesFor(sym) {
			for terminal := range first {
				add(Item{Rule: ruleIdx, Dot: 0, Lookahead: terminal})
			}
		}
	}
	out := make([]Item, 0, len(set))
	for it := range set {
		out = append(out, it)
	}
	sortItems(out)
	return out
}

func (e *engine) gotoItems(items []Item, sym string) []Item {
	var kernel []Item
	for _, it := range items {
		r := e.rules[it.Rule]
		if it.Dot < len(r.Rhs) && r.Rhs[it.Dot] == sym {
			kernel = append(kernel, Item{Rule: it.Rule, Dot: it.Dot + 1, Lookahead: it.Lookahead})
		}
	}
	if len(kernel) == 0 {
		return nil
	}
	return e.closure(kernel)
}

// ---------- canonical LR(1) collection ----------

func (e *engine) canonicalCollection() ([]*canonState, bool, error) {
	first := e.closure([]Item{{Rule: e.augRule, Dot: 0, Lookahead: grammar.EOF}})
	states := []*canonState{{id: 0, items: first, trans: map[string]int{}}}
	index := map[string]int{e.stateSig(first): 0}
	incomplete := false

	for queue := 0; queue < len(states); queue++ {
		s := states[queue]
		syms := symbolsAfterDot(e, s.items)
		for _, sym := range syms {
			next := e.gotoItems(s.items, sym)
			sig := e.stateSig(next)
			id, ok := index[sig]
			if !ok {
				if len(states) >= StateLimit {
					incomplete = true
					break
				}
				id = len(states)
				index[sig] = id
				states = append(states, &canonState{id: id, items: next, trans: map[string]int{}})
			}
			s.trans[sym] = id
		}
		if incomplete {
			break
		}
	}
	return states, incomplete, nil
}

func symbolsAfterDot(e *engine, items []Item) []string {
	seen := map[string]struct{}{}
	var out []string
	for _, it := range items {
		r := e.rules[it.Rule]
		if it.Dot < len(r.Rhs) {
			sym := r.Rhs[it.Dot]
			if _, ok := seen[sym]; !ok {
				seen[sym] = struct{}{}
				out = append(out, sym)
			}
		}
	}
	sort.Strings(out)
	return out
}

// ---------- ACTION/GOTO construction ----------

func actionKey(a Action) string {
	return fmt.Sprintf("%s|%d|%s", a.Kind, a.State, a.RuleID)
}

func refOf(a Action) ActionRef {
	return ActionRef{Kind: a.Kind, State: a.State, Rule: a.Rule, RuleID: a.RuleID}
}

// addAction merges identical candidates while unioning contributor states.
func addAction(cells map[string][]Action, sym string, a Action) {
	for i, existing := range cells[sym] {
		if actionKey(existing) == actionKey(a) {
			cells[sym][i].Contributors = unionInts(existing.Contributors, a.Contributors)
			return
		}
	}
	a.Contributors = append([]int(nil), a.Contributors...)
	sort.Ints(a.Contributors)
	cells[sym] = append(cells[sym], a)
}

func unionInts(a, b []int) []int {
	seen := map[int]struct{}{}
	out := make([]int, 0, len(a)+len(b))
	for _, v := range append(append([]int(nil), a...), b...) {
		if _, ok := seen[v]; !ok {
			seen[v] = struct{}{}
			out = append(out, v)
		}
	}
	sort.Ints(out)
	return out
}

func intersectInts(a, b []int) []int {
	set := map[int]struct{}{}
	for _, v := range a {
		set[v] = struct{}{}
	}
	out := make([]int, 0)
	for _, v := range b {
		if _, ok := set[v]; ok {
			out = append(out, v)
		}
	}
	sort.Ints(out)
	return out
}

// classifyConflicts examines every candidate pair in a cell. A pair is
// canonical when the contributor sets share an LR(1) state, otherwise the
// conflict only exists because of the merge.
func classifyConflicts(actions []Action, stateID int, lookahead string) []Conflict {
	var out []Conflict
	for i := 0; i < len(actions); i++ {
		for j := i + 1; j < len(actions); j++ {
			a, b := actions[i], actions[j]
			typ := pairType(a, b)
			if typ == "" {
				continue
			}
			shared := intersectInts(a.Contributors, b.Contributors)
			scope := "merge"
			if len(shared) > 0 {
				scope = "canonical"
			}
			out = append(out, Conflict{
				State: stateID, Lookahead: lookahead,
				Type: typ, Scope: scope,
				Left: refOf(a), Right: refOf(b),
				SharedStates: shared,
			})
		}
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Type != out[j].Type {
			return out[i].Type < out[j].Type
		}
		return out[i].Scope < out[j].Scope
	})
	return out
}

func pairType(a, b Action) string {
	switch {
	case a.Kind == "shift" && b.Kind == "shift":
		return "shift-shift"
	case a.Kind == "accept" || b.Kind == "accept":
		return "accept-reduce"
	case a.Kind == "shift" || b.Kind == "shift":
		return "shift-reduce"
	default:
		if a.RuleID != b.RuleID {
			return "reduce-reduce"
		}
		return "" // same reduce contributed from several states: not a conflict
	}
}

func tally(table *Table) {
	for _, s := range table.States {
		for _, cf := range s.Conflicts {
			switch {
			case cf.Type == "shift-reduce" && cf.Scope == "canonical":
				table.Counts.CanonicalShiftReduce++
			case cf.Type == "reduce-reduce" && cf.Scope == "canonical":
				table.Counts.CanonicalReduceReduce++
			case cf.Type == "shift-reduce" && cf.Scope == "merge":
				table.Counts.MergeShiftReduce++
			case cf.Type == "reduce-reduce" && cf.Scope == "merge":
				table.Counts.MergeReduceReduce++
			default:
				table.Counts.Other++
			}
			table.Conflicts = append(table.Conflicts, cf)
		}
	}
}

func (e *engine) canonicalTable(states []*canonState) *Table {
	t := &Table{Kind: "lr1", Conflicts: []Conflict{}}
	for _, s := range states {
		view := StateView{
			ID:          s.id,
			CoreID:      e.coreSig(s.items),
			Sig:         e.stateSig(s.items),
			Transitions: map[string]int{},
			Actions:     map[string][]Action{},
			Gotos:       map[string]int{},
			Conflicts:   []Conflict{},
		}
		for _, it := range s.items {
			view.Items = append(view.Items, ItemView{
				Rule: it.Rule, RuleID: e.rules[it.Rule].ID,
				Dot: it.Dot, Lookahead: it.Lookahead,
			})
			r := e.rules[it.Rule]
			if it.Dot == len(r.Rhs) {
				if it.Rule == e.augRule {
					addAction(view.Actions, grammar.EOF, Action{
						Kind: "accept", Contributors: []int{s.id},
					})
				} else {
					addAction(view.Actions, it.Lookahead, Action{
						Kind: "reduce", Rule: it.Rule, RuleID: r.ID,
						Contributors: []int{s.id},
					})
				}
			}
		}
		for sym, target := range s.trans {
			view.Transitions[sym] = target
			if e.isNT(sym) {
				view.Gotos[sym] = target
			} else {
				addAction(view.Actions, sym, Action{
					Kind: "shift", State: target, Contributors: []int{s.id},
				})
			}
		}
		for sym, acts := range view.Actions {
			sort.Slice(acts, func(i, j int) bool { return actionKey(acts[i]) < actionKey(acts[j]) })
			view.Actions[sym] = acts
			view.Conflicts = append(view.Conflicts, classifyConflicts(acts, s.id, sym)...)
		}
		t.States = append(t.States, view)
	}
	tally(t)
	return t
}

// ---------- LALR construction by LR(0)-core merging ----------

func (e *engine) lalrTable(states []*canonState) *Table {
	// Group canonical states by LR(0) core, keeping first-seen order.
	var groupOrder []string
	groups := map[string][]int{}
	for _, s := range states {
		core := e.coreSig(s.items)
		if _, ok := groups[core]; !ok {
			groupOrder = append(groupOrder, core)
		}
		groups[core] = append(groups[core], s.id)
	}
	lalrID := map[string]int{}
	for i, core := range groupOrder {
		lalrID[core] = i
	}
	canonToLALR := make([]int, len(states))
	for core, ids := range groups {
		for _, id := range ids {
			canonToLALR[id] = lalrID[core]
		}
	}

	t := &Table{Kind: "lalr", Conflicts: []Conflict{}}
	for _, core := range groupOrder {
		memberIDs := groups[core]
		id := lalrID[core]
		// Merge items: key (rule id, dot) -> lookahead -> canonical states.
		type itemKey2 struct {
			ruleID string
			dot    int
		}
		merged := map[itemKey2]map[string][]int{}
		var keyOrder []itemKey2
		actions := map[string][]Action{}
		gotos := map[string]int{}
		trans := map[string]int{}

		for _, cid := range memberIDs {
			cs := states[cid]
			for _, it := range cs.items {
				r := e.rules[it.Rule]
				k := itemKey2{ruleID: r.ID, dot: it.Dot}
				if _, ok := merged[k]; !ok {
					merged[k] = map[string][]int{}
					keyOrder = append(keyOrder, k)
				}
				merged[k][it.Lookahead] = append(merged[k][it.Lookahead], cid)
			}
			// Merge table cells; shift targets are mapped to LALR states
			// before comparison, as required.
			for sym, acts := range e.canonicalTableCells(cs) {
				for _, a := range acts {
					if a.Kind == "shift" {
						a.State = canonToLALR[a.State]
					}
					a.Contributors = []int{cid}
					addAction(actions, sym, a)
				}
			}
			for sym, target := range cs.trans {
				mapped := canonToLALR[target]
				if prev, ok := trans[sym]; ok && prev != mapped {
					// Mathematically unreachable for equal LR(0) cores; keep
					// the anomaly visible instead of silently overwriting.
					trans[sym] = -1
				} else {
					trans[sym] = mapped
				}
				if e.isNT(sym) {
					gotos[sym] = mapped
				}
			}
		}

		sort.Slice(keyOrder, func(i, j int) bool {
			if keyOrder[i].ruleID != keyOrder[j].ruleID {
				return keyOrder[i].ruleID < keyOrder[j].ruleID
			}
			return keyOrder[i].dot < keyOrder[j].dot
		})
		view := StateView{
			ID: id, CoreID: core, Sig: core,
			CanonicalIDs: append([]int(nil), memberIDs...),
			Transitions:  trans, Actions: actions, Gotos: gotos,
			Conflicts: []Conflict{},
		}
		ruleIdxByID := map[string]int{}
		for _, r := range e.rules {
			ruleIdxByID[r.ID] = r.Index
		}
		for _, k := range keyOrder {
			var las []string
			for la := range merged[k] {
				las = append(las, la)
			}
			sort.Strings(las)
			iv := ItemView{Rule: ruleIdxByID[k.ruleID], RuleID: k.ruleID, Dot: k.dot}
			for _, la := range las {
				ids := append([]int(nil), merged[k][la]...)
				sort.Ints(ids)
				iv.Origins = append(iv.Origins, LookaheadOrigin{Terminal: la, States: ids})
			}
			view.Items = append(view.Items, iv)
		}
		for sym, acts := range actions {
			sort.Slice(acts, func(i, j int) bool { return actionKey(acts[i]) < actionKey(acts[j]) })
			actions[sym] = acts
			view.Conflicts = append(view.Conflicts, classifyConflicts(acts, id, sym)...)
		}
		t.States = append(t.States, view)
	}
	tally(t)
	return t
}

// canonicalTableCells reproduces the ACTION candidates of one LR(1) state
// without rebuilding the whole table, so LALR merging can reuse them.
func (e *engine) canonicalTableCells(s *canonState) map[string][]Action {
	cells := map[string][]Action{}
	for _, it := range s.items {
		r := e.rules[it.Rule]
		if it.Dot != len(r.Rhs) {
			continue
		}
		if it.Rule == e.augRule {
			addAction(cells, grammar.EOF, Action{Kind: "accept", Contributors: []int{s.id}})
		} else {
			addAction(cells, it.Lookahead, Action{
				Kind: "reduce", Rule: it.Rule, RuleID: r.ID,
				Contributors: []int{s.id},
			})
		}
	}
	for sym, target := range s.trans {
		if !e.isNT(sym) {
			addAction(cells, sym, Action{Kind: "shift", State: target, Contributors: []int{s.id}})
		}
	}
	return cells
}
