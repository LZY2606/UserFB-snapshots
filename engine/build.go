package engine

import (
	"fmt"
	"sort"
	"strings"
)

// Action kinds.
const (
	ActShift  = "shift"
	ActReduce = "reduce"
	ActAccept = "accept"
)

// Conflict classifications for candidate action pairs.
const (
	ClassOriginal = "original"  // pair coexisted in one contributing LR(1) cell
	ClassMergeNew = "merge-new" // pair only appears after LALR merging
	KindSR        = "shift-reduce"
	KindRR        = "reduce-reduce"
)

// Action is one candidate in an ACTION cell. Cells always keep the full
// candidate set; the engine never applies a default priority.
type Action struct {
	Kind        string `json:"kind"`
	State       int    `json:"state,omitempty"` // shift target, table-local id (-1 when capped)
	TargetKey   string `json:"targetKey,omitempty"`
	Prod        int    `json:"prod,omitempty"` // index in Grammar.All
	ProdID      string `json:"prodId,omitempty"`
	ProdDisplay string `json:"prodDisplay,omitempty"`
	Key         string `json:"key"`
	Label       string `json:"label"`
	Capped      bool   `json:"capped,omitempty"`
}

// Derivation explains one lookahead propagation step inside an LR(1) closure.
type Derivation struct {
	FromProdID    string   `json:"fromProdId"`
	FromDot       int      `json:"fromDot"`
	FromLookahead string   `json:"fromLookahead"`
	ToLookahead   string   `json:"toLookahead"`
	Suffix        []string `json:"suffix"`
	Rule          string   `json:"rule"`
}

// LASource points at the original LR(1) state/item that contributed a merged
// lookahead (the "production source" trace required by the task).
type LASource struct {
	LA       string `json:"la"`
	LR1State int    `json:"lr1State"`
	Label    string `json:"label"`
	ProdID   string `json:"prodId"`
	LHS      string `json:"lhs"`
	Dot      int    `json:"dot"`
}

// LAProv groups provenance entries by merged lookahead terminal.
type LAProv struct {
	LA      string     `json:"la"`
	Sources []LASource `json:"sources"`
}

// ItemView is the JSON representation of one item (production + dot + LA).
type ItemView struct {
	ProdIndex   int          `json:"prodIndex"`
	ProdID      string       `json:"prodId"`
	LHS         string       `json:"lhs"`
	RHS         []string     `json:"rhs"`
	Dot         int          `json:"dot"`
	Lookaheads  []string     `json:"lookaheads"`
	Key         string       `json:"key"`
	CoreKey     string       `json:"coreKey"`
	Display     string       `json:"display"`
	Complete    bool         `json:"complete"`
	Epsilon     bool         `json:"epsilon"`
	Kernel      bool         `json:"kernel"`
	DerivedFrom []Derivation `json:"derivedFrom,omitempty"`
	Provenance  []LAProv     `json:"provenance,omitempty"`
}

// TransitionView is one GOTO edge of a state.
type TransitionView struct {
	Symbol string `json:"symbol"`
	To     int    `json:"to"`
	ToKey  string `json:"toKey"`
	Capped bool   `json:"capped,omitempty"`
}

// StateView is one state of either table. Numeric ids are display labels only;
// stable identity is Key (LR1 full item-set identity) / CoreKey (LR0 kernel).
type StateView struct {
	ID          int              `json:"id"`
	Label       string           `json:"label"`
	Key         string           `json:"key"`
	CoreKey     string           `json:"coreKey"`
	Items       []ItemView       `json:"items"`
	Kernel      []ItemView       `json:"kernel"`
	Transitions []TransitionView `json:"transitions"`
	SourceLR1   []int            `json:"sourceLr1States,omitempty"`
	Capped      bool             `json:"capped,omitempty"`
}

// CellSource records one contributing LR(1) cell for an LALR conflict pair.
type CellSource struct {
	LR1StateID int      `json:"lr1StateId"`
	Label      string   `json:"label"`
	StateKey   string   `json:"stateKey"`
	Actions    []Action `json:"actions"`
	MappedKeys []string `json:"mappedKeys"`
	HasPair    bool     `json:"hasPair"`
}

// Conflict is a single candidate-action pair flagged by classification.
type Conflict struct {
	ID             string       `json:"id"`
	Scope          string       `json:"scope"` // lr1 | lalr
	StateID        int          `json:"stateId"`
	StateKey       string       `json:"stateKey"`
	StateLabel     string       `json:"stateLabel"`
	Terminal       string       `json:"terminal"`
	CellKey        string       `json:"cellKey"`
	Kind           string       `json:"kind"`
	PairKey        string       `json:"pairKey"`
	ActionA        Action       `json:"actionA"`
	ActionB        Action       `json:"actionB"`
	Classification string       `json:"classification"` // original | merge-new
	MergeNew       bool         `json:"mergeNew"`
	Sources        []CellSource `json:"sources,omitempty"`
}

// MergeGroup describes one LALR state and the LR(1) states merged into it.
type MergeGroup struct {
	LALRID int    `json:"lalrStateId"`
	Key    string `json:"key"`
	Label  string `json:"label"`
	LR1IDs []int  `json:"lr1StateIds"`
}

// TableView is a complete ACTION/GOTO table plus its states and conflicts.
type TableView struct {
	Mode              string                         `json:"mode"`
	States            []StateView                    `json:"states"`
	Action            map[string]map[string][]Action `json:"action"`
	Goto              map[string]map[string]int      `json:"goto"`
	Columns           []string                       `json:"columns"`
	Conflicts         []Conflict                     `json:"conflicts"`
	SRConflicts       []Conflict                     `json:"shiftReduceConflicts"`
	RRConflicts       []Conflict                     `json:"reduceReduceConflicts"`
	MergeOnly         []Conflict                     `json:"mergeOnlyConflicts"`
	MergeGroups       []MergeGroup                   `json:"mergeGroups,omitempty"`
	StateCount        int                            `json:"stateCount"`
	ConflictCellCount int                            `json:"conflictCellCount"`
	Complete          bool                           `json:"complete"`
}

// GrammarView is the normalized grammar as sent to the page.
type GrammarView struct {
	Start          string     `json:"start"`
	AugmentedStart string     `json:"augmentedStart"`
	Terminals      []string   `json:"terminals"`
	Nonterminals   []string   `json:"nonterminals"`
	Rules          []RuleView `json:"rules"`
	Notes          []string   `json:"notes"`
}

// RuleView is one normalized production.
type RuleView struct {
	ID      string   `json:"id"`
	LHS     string   `json:"lhs"`
	RHS     []string `json:"rhs"`
	Display string   `json:"display"`
	Epsilon bool     `json:"epsilon"`
}

// Analysis is the full build result returned by /api/analyze.
type Analysis struct {
	Status     string      `json:"status"` // complete | incomplete
	Truncated  bool        `json:"truncated"`
	Notice     string      `json:"notice,omitempty"`
	MaxStates  int         `json:"maxStates"`
	Grammar    GrammarView `json:"grammar"`
	LR1        *TableView  `json:"lr1"`
	LALR       *TableView  `json:"lalr,omitempty"`
	MergeOnly  []Conflict  `json:"mergeOnlyConflicts"`
	Tokens     []string    `json:"tokens"`
	TokenError string      `json:"tokenError,omitempty"`
}

// BuildResult keeps the internal tables needed by the parser session.
type BuildResult struct {
	G         *Grammar
	LR1       *Table
	LALR      *Table
	Truncated bool
	Notice    string
	MaxStates int
}

// Table is the internal table used by the parser.
type Table struct {
	Mode      string
	G         *Grammar
	View      *TableView
	Action    map[int]map[string][]*Action
	Goto      map[int]map[string]int
	Conflicts []Conflict
	MergeOnly []Conflict
}

// --- internal LR(1) construction ---

type coreItem struct{ p, dot int }

type lr1Item struct {
	core  coreItem
	la    map[string]bool
	deriv []Derivation
}

type bState struct {
	id          int
	key         string
	coreKey     string
	items       map[coreItem]*lr1Item
	order       []coreItem // sorted later where needed
	trans       map[string]int
	cappedTrans map[string]bool
}

func coreKeyOf(g *Grammar, c coreItem) string {
	p := g.All[c.p]
	return fmt.Sprintf("%s#%d", p.ID, c.dot)
}

// kernelItem reports whether an item belongs to the LR(0) core per the task
// definition: dot not at the leftmost position, plus the augmented start item
// (whose initial form S′→·S sits at dot 0).
func kernelItem(g *Grammar, c coreItem) bool {
	return c.p == g.Aug.Index || c.dot > 0
}

func stateCoreKey(g *Grammar, cores []coreItem) string {
	keys := make([]string, 0, len(cores))
	for _, c := range cores {
		if kernelItem(g, c) {
			keys = append(keys, coreKeyOf(g, c))
		}
	}
	sort.Strings(keys)
	return "CORE{" + strings.Join(keys, "|") + "}"
}

func itemDisplay(g *Grammar, c coreItem) string {
	p := g.All[c.p]
	rhs := p.RHS
	if p.Epsilon {
		return fmt.Sprintf("%s → · ε", p.LHS)
	}
	left := strings.Join(rhs[:c.dot], " ")
	right := strings.Join(rhs[c.dot:], " ")
	if c.dot == 0 {
		return fmt.Sprintf("%s → · %s", p.LHS, right)
	}
	if c.dot >= len(rhs) {
		return fmt.Sprintf("%s → %s ·", p.LHS, strings.Join(rhs, " "))
	}
	return fmt.Sprintf("%s → %s · %s", p.LHS, left, right)
}

func newReduceAction(g *Grammar, p *Prod) *Action {
	return &Action{
		Kind:        ActReduce,
		Prod:        p.Index,
		ProdID:      p.ID,
		ProdDisplay: p.Display(),
		Key:         "reduce|" + p.ID,
		Label:       "归约 " + p.Display(),
	}
}

func newAcceptAction() *Action {
	return &Action{Kind: ActAccept, Key: "accept", Label: "接受输入"}
}

func newShiftAction(g *Grammar, symbol string, targetID int, targetKey string, capped bool) *Action {
	a := &Action{
		Kind:      ActShift,
		State:     targetID,
		TargetKey: targetKey,
		Key:       "shift|" + targetKey,
		Capped:    capped,
		Label:     fmt.Sprintf("移进 %s → I%d", symbol, targetID),
	}
	if capped || targetID < 0 {
		a.State = -1
		a.Key = "shift|capped:" + symbol
		a.Label = fmt.Sprintf("移进 %s →（状态上限，目标未构造）", symbol)
	}
	return a
}

func pairKind(a, b *Action) string {
	if (a.Kind == ActShift && b.Kind == ActReduce) || (a.Kind == ActReduce && b.Kind == ActShift) {
		return KindSR
	}
	if a.Kind == ActReduce && b.Kind == ActReduce {
		return KindRR
	}
	return "other"
}

func conflictID(scope, cellKey, pairKey string) string {
	h := fmt.Sprintf("%x", hashString(cellKey+"\x00"+pairKey))
	return fmt.Sprintf("%s-%s", scope, h[:12])
}

// Build runs the full pipeline and assembles the API Analysis plus internal
// tables for the parser.
func Build(in *GrammarInput, tokens []string, maxStates int) (*BuildResult, *Analysis, error) {
	g, err := Normalize(in)
	if err != nil {
		return nil, nil, err
	}
	if maxStates <= 0 {
		maxStates = 2000
	}
	lr1BS, truncated := buildLR1States(g, maxStates)
	lr1Table := buildLR1Table(g, lr1BS, truncated)
	lalrTable := buildLALRTable(g, lr1BS, lr1Table)

	br := &BuildResult{G: g, LR1: lr1Table, LALR: lalrTable, Truncated: truncated, MaxStates: maxStates}
	if truncated {
		br.Notice = fmt.Sprintf("规范 LR(1) 状态数达到上限 %d，以下为已完成部分；结果为 incomplete，不能据此宣称无冲突或两表等价。", maxStates)
	}

	an := &Analysis{
		Status:    "complete",
		Truncated: truncated,
		Notice:    br.Notice,
		MaxStates: maxStates,
		Grammar:   grammarView(g),
		LR1:       lr1Table.View,
		LALR:      lalrTable.View,
		MergeOnly: lalrTable.MergeOnly,
		Tokens:    append([]string{}, tokens...),
	}
	if truncated {
		an.Status = "incomplete"
	}
	if err := g.ValidateTokens(tokens); err != nil {
		an.TokenError = err.Error()
	}
	return br, an, nil
}

func grammarView(g *Grammar) GrammarView {
	v := GrammarView{
		Start:          g.Start,
		AugmentedStart: g.AugLHS,
		Terminals:      append([]string{}, g.Terminals...),
		Nonterminals:   append([]string{}, g.Nonterminals...),
		Notes:          append([]string{}, g.Notes...),
	}
	for _, p := range g.Prods {
		v.Rules = append(v.Rules, RuleView{ID: p.ID, LHS: p.LHS, RHS: append([]string{}, p.RHS...), Display: p.Display(), Epsilon: p.Epsilon})
	}
	return v
}

// buildLR1States performs the canonical LR(1) collection with a deterministic
// signature registry so identical item sets reuse the same state (this is what
// makes repeated refreshes / the recovery grammar converge instead of
// generating infinite states).
func buildLR1States(g *Grammar, maxStates int) ([]*bState, bool) {
	aug := g.Aug.Index
	states := []*bState{}
	keyToID := map[string]int{}
	queue := []int{}
	truncated := false

	closure := func(seed []*lr1Item) map[coreItem]*lr1Item {
		m := map[coreItem]*lr1Item{}
		var wl []coreItem
		queued := map[coreItem]bool{}
		add := func(c coreItem, las map[string]bool, ders []Derivation) {
			it, ok := m[c]
			if !ok {
				it = &lr1Item{core: c, la: map[string]bool{}}
				m[c] = it
				wl = append(wl, c)
				queued[c] = true
			}
			grew := false
			for l := range las {
				if !it.la[l] {
					it.la[l] = true
					grew = true
				}
			}
			if len(ders) > 0 {
				it.deriv = appendDerivations(it.deriv, ders)
			}
			if grew && !queued[c] {
				wl = append(wl, c)
				queued[c] = true
			}
		}
		for _, s := range seed {
			add(s.core, s.la, s.deriv)
		}
		for len(wl) > 0 {
			c := wl[0]
			wl = wl[1:]
			queued[c] = false
			it := m[c]
			p := g.All[c.p]
			if c.dot >= len(p.RHS) {
				continue
			}
			X := p.RHS[c.dot]
			if !g.NTSet[X] {
				continue // terminal after dot: shift item, no closure
			}
			suffix := append([]string{}, p.RHS[c.dot+1:]...)
			parentLAs := SortedKeys(it.la)
			for _, a := range parentLAs {
				bset := g.FirstSequence(suffix, a)
				rule := firstRuleText(g, suffix, a, bset)
				for _, q := range g.ProdsOfNT[X] {
					for _, b := range SortedKeys(bset) {
						d := Derivation{
							FromProdID:    p.ID,
							FromDot:       c.dot,
							FromLookahead: a,
							ToLookahead:   b,
							Suffix:        append([]string{}, suffix...),
							Rule:          rule,
						}
						add(coreItem{p: q.Index, dot: 0}, map[string]bool{b: true}, []Derivation{d})
					}
				}
			}
		}
		return m
	}

	obtain := func(seed []*lr1Item) (int, bool) {
		m := closure(seed)
		cores := make([]coreItem, 0, len(m))
		for c := range m {
			cores = append(cores, c)
		}
		sort.Slice(cores, func(i, j int) bool {
			if cores[i].p != cores[j].p {
				return cores[i].p < cores[j].p
			}
			return cores[i].dot < cores[j].dot
		})
		sigs := make([]string, 0, len(cores))
		for _, c := range cores {
			las := SortedKeys(m[c].la)
			sigs = append(sigs, fmt.Sprintf("%s#%d#%s", g.All[c.p].ID, c.dot, strings.Join(las, ",")))
		}
		key := "LR1{" + strings.Join(sigs, "|") + "}"
		if id, ok := keyToID[key]; ok {
			return id, false
		}
		if len(states) >= maxStates {
			return -1, true
		}
		id := len(states)
		bs := &bState{
			id:          id,
			key:         key,
			items:       m,
			order:       cores,
			trans:       map[string]int{},
			cappedTrans: map[string]bool{},
		}
		bs.coreKey = stateCoreKey(g, cores)
		states = append(states, bs)
		keyToID[key] = id
		queue = append(queue, id)
		return id, false
	}

	// I0 = closure of the augmented start item with EOF lookahead.
	obtain([]*lr1Item{{core: coreItem{p: aug, dot: 0}, la: map[string]bool{EOF: true}}})

	for head := 0; head < len(queue); head++ {
		s := states[queue[head]]
		symSet := map[string]bool{}
		for _, c := range s.order {
			p := g.All[c.p]
			if c.dot < len(p.RHS) {
				symSet[p.RHS[c.dot]] = true
			}
		}
		for _, X := range SortedStrings(symSet) {
			var seed []*lr1Item
			for _, c := range s.order {
				p := g.All[c.p]
				if c.dot < len(p.RHS) && p.RHS[c.dot] == X {
					laCopy := map[string]bool{}
					for l := range s.items[c].la {
						laCopy[l] = true
					}
					seed = append(seed, &lr1Item{core: coreItem{p: c.p, dot: c.dot + 1}, la: laCopy})
				}
			}
			tid, capped := obtain(seed)
			if capped {
				truncated = true
				s.trans[X] = -1
				s.cappedTrans[X] = true
			} else {
				s.trans[X] = tid
			}
		}
	}
	return states, truncated
}

func firstRuleText(g *Grammar, suffix []string, fromLA string, got map[string]bool) string {
	parts := append([]string{}, suffix...)
	parts = append(parts, fromLA)
	want := "FIRST(" + strings.Join(suffix, " ")
	if len(suffix) == 0 {
		want = "FIRST(" + fromLA + ")"
	} else {
		want += " + " + fromLA + ")"
	}
	tos := SortedKeys(got)
	return want + " = {" + strings.Join(tos, ",") + "}"
}

func appendDerivations(dst, add []Derivation) []Derivation {
	seen := map[string]bool{}
	for _, d := range dst {
		seen[derivKey(d)] = true
	}
	for _, d := range add {
		k := derivKey(d)
		if !seen[k] {
			seen[k] = true
			dst = append(dst, d)
		}
	}
	return dst
}

func derivKey(d Derivation) string {
	return fmt.Sprintf("%s@%d:%s->%s(%s)", d.FromProdID, d.FromDot, d.FromLookahead, d.ToLookahead, strings.Join(d.Suffix, ","))
}

func hashString(s string) uint64 {
	var h uint64 = 1469598103934665603
	for i := 0; i < len(s); i++ {
		h ^= uint64(s[i])
		h *= 1099511628211
	}
	return h
}

// buildLR1Table renders states, ACTION/GOTO and the original conflict pairs.
func buildLR1Table(g *Grammar, bs []*bState, truncated bool) *Table {
	t := &Table{Mode: "lr1", G: g, Action: map[int]map[string][]*Action{}, Goto: map[int]map[string]int{}, Conflicts: []Conflict{}}
	view := &TableView{
		Mode: "lr1", Columns: append(append([]string{}, g.Terminals...), EOF), Complete: !truncated,
		Conflicts: []Conflict{}, SRConflicts: []Conflict{}, RRConflicts: []Conflict{},
	}
	t.View = view

	for _, s := range bs {
		sv := StateView{
			ID: s.id, Label: fmt.Sprintf("I%d", s.id), Key: s.key, CoreKey: s.coreKey,
			Items: []ItemView{}, Kernel: []ItemView{}, Transitions: []TransitionView{},
		}
		for _, c := range s.order {
			it := s.items[c]
			iv := makeItemView(g, c, SortedKeys(it.la), false)
			iv.DerivedFrom = append([]Derivation{}, it.deriv...)
			sv.Items = append(sv.Items, iv)
			if iv.Kernel {
				sv.Kernel = append(sv.Kernel, iv)
			}
		}
		for _, sym := range sortedTransSymbols(s) {
			tid := s.trans[sym]
			tv := TransitionView{Symbol: sym, To: tid, Capped: s.cappedTrans[sym]}
			if tid >= 0 {
				tv.ToKey = bs[tid].key
			}
			sv.Transitions = append(sv.Transitions, tv)
		}
		if s.cappedTrans != nil && len(s.cappedTrans) > 0 {
			// state itself is complete as constructed; only some edges capped
		}
		view.States = append(view.States, sv)
	}

	for _, s := range bs {
		cellMap := map[string]map[string]*Action{}
		gotoMap := map[string]int{}
		addAction := func(term string, a *Action) {
			cell, ok := cellMap[term]
			if !ok {
				cell = map[string]*Action{}
				cellMap[term] = cell
			}
			if _, exists := cell[a.Key]; !exists {
				cell[a.Key] = a
			}
		}
		for _, c := range s.order {
			p := g.All[c.p]
			if c.dot >= len(p.RHS) {
				if c.p == g.Aug.Index {
					addAction(EOF, newAcceptAction())
				} else {
					for _, la := range SortedKeys(s.items[c].la) {
						addAction(la, newReduceAction(g, p))
					}
				}
				continue
			}
			X := p.RHS[c.dot]
			if g.TerminalSet[X] {
				tid := s.trans[X]
				var targetKey string
				capped := s.cappedTrans[X] || tid < 0
				if tid >= 0 {
					targetKey = bs[tid].key
				}
				addAction(X, newShiftAction(g, X, tid, targetKey, capped))
			} else {
				if tid, ok := s.trans[X]; ok && tid >= 0 {
					gotoMap[X] = tid
				}
			}
		}
		t.Action[s.id] = finalizeCells(cellMap)
		t.Goto[s.id] = gotoMap

		// conflicts: one record per candidate-action pair
		for _, term := range SortedKeys(cellMap) {
			acts := actionsSorted(cellMap[term])
			if len(acts) < 2 {
				continue
			}
			cellKey := s.key + "@" + term
			for i := 0; i < len(acts); i++ {
				for j := i + 1; j < len(acts); j++ {
					a, b := acts[i], acts[j]
					cf := Conflict{
						Scope: "lr1", StateID: s.id, StateKey: s.key, StateLabel: fmt.Sprintf("I%d", s.id),
						Terminal: term, CellKey: cellKey, Kind: pairKind(a, b),
						PairKey: a.Key + "||" + b.Key, ActionA: *a, ActionB: *b,
						Classification: ClassOriginal,
					}
					cf.ID = conflictID("lr1", cellKey, cf.PairKey)
					t.Conflicts = append(t.Conflicts, cf)
				}
			}
		}
	}

	view.Action = actionViewMap(t.Action)
	view.Goto = gotoViewMap(t.Goto)
	view.Conflicts = t.Conflicts
	for _, cf := range t.Conflicts {
		if cf.Kind == KindSR {
			view.SRConflicts = append(view.SRConflicts, cf)
		} else if cf.Kind == KindRR {
			view.RRConflicts = append(view.RRConflicts, cf)
		}
	}
	view.StateCount = len(bs)
	view.ConflictCellCount = countConflictCells(t.Conflicts)
	return t
}

func sortedTransSymbols(s *bState) []string {
	out := make([]string, 0, len(s.trans))
	for k := range s.trans {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func makeItemView(g *Grammar, c coreItem, las []string, withProv bool) ItemView {
	p := g.All[c.p]
	iv := ItemView{
		ProdIndex: c.p, ProdID: p.ID, LHS: p.LHS, RHS: append([]string{}, p.RHS...),
		Dot: c.dot, Lookaheads: las, Key: fmt.Sprintf("%s#%d#%s", p.ID, c.dot, strings.Join(las, ",")),
		CoreKey: coreKeyOf(g, c), Display: itemDisplay(g, c),
		Complete: c.dot >= len(p.RHS), Epsilon: p.Epsilon, Kernel: kernelItem(g, c),
	}
	return iv
}

func finalizeCells(cellMap map[string]map[string]*Action) map[string][]*Action {
	out := map[string][]*Action{}
	for term, m := range cellMap {
		out[term] = actionsSorted(m)
	}
	return out
}

func actionsSorted(m map[string]*Action) []*Action {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	out := make([]*Action, 0, len(keys))
	for _, k := range keys {
		out = append(out, m[k])
	}
	return out
}

func actionViewMap(in map[int]map[string][]*Action) map[string]map[string][]Action {
	out := map[string]map[string][]Action{}
	for sid, cells := range in {
		sm := map[string][]Action{}
		for term, acts := range cells {
			as := make([]Action, 0, len(acts))
			for _, a := range acts {
				as = append(as, *a)
			}
			sm[term] = as
		}
		out[fmt.Sprintf("%d", sid)] = sm
	}
	return out
}

func gotoViewMap(in map[int]map[string]int) map[string]map[string]int {
	out := map[string]map[string]int{}
	for sid, gm := range in {
		sm := map[string]int{}
		for sym, tid := range gm {
			sm[sym] = tid
		}
		out[fmt.Sprintf("%d", sid)] = sm
	}
	return out
}

func countConflictCells(cfs []Conflict) int {
	seen := map[string]bool{}
	for _, cf := range cfs {
		seen[cf.CellKey] = true
	}
	return len(seen)
}

// --- LALR merging by LR(0) kernel core ---

type lalrGroup struct {
	id    int
	key   string
	lr1   []int
	items map[coreItem]*lalrItem
	order []coreItem
}

type lalrItem struct {
	core coreItem
	la   map[string]bool
	prov map[string][]LASource
}

func buildLALRTable(g *Grammar, bs []*bState, lr1 *Table) *Table {
	t := &Table{
		Mode: "lalr", G: g,
		Action:    map[int]map[string][]*Action{},
		Goto:      map[int]map[string]int{},
		Conflicts: []Conflict{}, MergeOnly: []Conflict{},
	}
	view := &TableView{
		Mode: "lalr", Columns: append(append([]string{}, g.Terminals...), EOF), Complete: lr1.View.Complete,
		Conflicts: []Conflict{}, SRConflicts: []Conflict{}, RRConflicts: []Conflict{},
		MergeOnly: []Conflict{}, MergeGroups: []MergeGroup{},
	}
	t.View = view

	// Groups are ordered by first-seen core key, which is ascending min LR1 id.
	coreOrder := []string{}
	groupsByKey := map[string][]int{}
	for _, s := range bs {
		if _, ok := groupsByKey[s.coreKey]; !ok {
			coreOrder = append(coreOrder, s.coreKey)
		}
		groupsByKey[s.coreKey] = append(groupsByKey[s.coreKey], s.id)
	}
	groupOf := map[int]int{}
	groups := make([]*lalrGroup, 0, len(coreOrder))
	for gid, key := range coreOrder {
		ids := append([]int{}, groupsByKey[key]...)
		sort.Ints(ids)
		for _, sid := range ids {
			groupOf[sid] = gid
		}
		g := &lalrGroup{id: gid, key: key, lr1: ids, items: map[coreItem]*lalrItem{}}
		groups = append(groups, g)
		view.MergeGroups = append(view.MergeGroups, MergeGroup{LALRID: gid, Key: key, Label: fmt.Sprintf("L%d", gid), LR1IDs: ids})
	}

	// Merge items: union lookaheads and keep per-LA provenance to LR1 states
	// and the exact production item that carried the lookahead.
	for _, gd := range groups {
		orderSet := map[coreItem]bool{}
		for _, sid := range gd.lr1 {
			for _, c := range bs[sid].order {
				orderSet[c] = true
				mi, ok := gd.items[c]
				if !ok {
					mi = &lalrItem{core: c, la: map[string]bool{}, prov: map[string][]LASource{}}
					gd.items[c] = mi
					gd.order = append(gd.order, c)
				}
				it := bs[sid].items[c]
				p := g.All[c.p]
				for la := range it.la {
					if !mi.la[la] {
						mi.la[la] = true
					}
					mi.prov[la] = append(mi.prov[la], LASource{
						LA: la, LR1State: sid, Label: fmt.Sprintf("I%d", sid),
						ProdID: p.ID, LHS: p.LHS, Dot: c.dot,
					})
				}
			}
		}
		sort.Slice(gd.order, func(i, j int) bool {
			if gd.order[i].p != gd.order[j].p {
				return gd.order[i].p < gd.order[j].p
			}
			return gd.order[i].dot < gd.order[j].dot
		})
		_ = orderSet
	}

	for _, gd := range groups {
		sv := StateView{
			ID: gd.id, Label: fmt.Sprintf("L%d", gd.id), Key: gd.key, CoreKey: gd.key,
			SourceLR1: append([]int{}, gd.lr1...),
			Items:     []ItemView{}, Kernel: []ItemView{}, Transitions: []TransitionView{},
		}
		for _, c := range gd.order {
			mi := gd.items[c]
			las := SortedKeys(mi.la)
			iv := makeItemView(g, c, las, true)
			for _, la := range las {
				srcs := dedupLASources(mi.prov[la])
				iv.Provenance = append(iv.Provenance, LAProv{LA: la, Sources: srcs})
			}
			sv.Items = append(sv.Items, iv)
			if iv.Kernel {
				sv.Kernel = append(sv.Kernel, iv)
			}
		}
		for _, sym := range lalrTransSymbols(gd, g) {
			tid, capped := lalrTarget(gd, sym, bs, groupOf)
			tv := TransitionView{Symbol: sym, To: tid, Capped: capped}
			if tid >= 0 {
				tv.ToKey = groups[tid].key
			}
			sv.Transitions = append(sv.Transitions, tv)
		}
		view.States = append(view.States, sv)
	}

	// ACTION/GOTO of the merged table. Shift targets are mapped to merged
	// states BEFORE candidate comparison (see conflict classification below).
	for _, gd := range groups {
		gid := gd.id
		cellMap := map[string]map[string]*Action{}
		gotoMap := map[string]int{}
		addAction := func(term string, a *Action) {
			cell, ok := cellMap[term]
			if !ok {
				cell = map[string]*Action{}
				cellMap[term] = cell
			}
			if _, exists := cell[a.Key]; !exists {
				cell[a.Key] = a
			}
		}
		for _, c := range gd.order {
			mi := gd.items[c]
			p := g.All[c.p]
			if c.dot >= len(p.RHS) {
				if c.p == g.Aug.Index {
					addAction(EOF, newAcceptAction())
				} else {
					for _, la := range SortedKeys(mi.la) {
						addAction(la, newReduceAction(g, p))
					}
				}
				continue
			}
			X := p.RHS[c.dot]
			if g.TerminalSet[X] {
				tid, capped := lalrTarget(gd, X, bs, groupOf)
				var targetKey string
				if tid >= 0 {
					targetKey = groups[tid].key
				}
				addAction(X, newShiftAction(g, X, tid, targetKey, capped))
			} else {
				if tid, capped := lalrTarget(gd, X, bs, groupOf); tid >= 0 && !capped {
					gotoMap[X] = tid
				}
			}
		}
		t.Action[gid] = finalizeCells(cellMap)
		t.Goto[gid] = gotoMap

		for _, term := range SortedKeys(cellMap) {
			acts := actionsSorted(cellMap[term])
			if len(acts) < 2 {
				continue
			}
			cellKey := gd.key + "@" + term
			for i := 0; i < len(acts); i++ {
				for j := i + 1; j < len(acts); j++ {
					a, b := acts[i], acts[j]
					cf := Conflict{
						Scope: "lalr", StateID: gid, StateKey: gd.key, StateLabel: fmt.Sprintf("L%d", gid),
						Terminal: term, CellKey: cellKey, Kind: pairKind(a, b),
						PairKey: a.Key + "||" + b.Key, ActionA: *a, ActionB: *b,
					}
					cf.ID = conflictID("lalr", cellKey, cf.PairKey)
					// Pair classification: original iff the pair (in merged
					// action identity space) coexisted in one contributing
					// LR(1) state's same terminal cell.
					original := false
					for _, sid := range gd.lr1 {
						srcActs := lr1.Action[sid][term]
						mapped := map[string]bool{}
						var mappedKeys []string
						var srcCopy []Action
						for _, sa := range srcActs {
							mk := mapLR1ActionKey(sa, groupOf, lr1)
							mapped[mk] = true
							mappedKeys = append(mappedKeys, mk)
							srcCopy = append(srcCopy, *sa)
						}
						hasPair := mapped[a.Key] && mapped[b.Key]
						if hasPair {
							original = true
						}
						cf.Sources = append(cf.Sources, CellSource{
							LR1StateID: sid, Label: fmt.Sprintf("I%d", sid), StateKey: bs[sid].key,
							Actions: srcCopy, MappedKeys: mappedKeys, HasPair: hasPair,
						})
					}
					if original {
						cf.Classification = ClassOriginal
					} else {
						cf.Classification = ClassMergeNew
						cf.MergeNew = true
						t.MergeOnly = append(t.MergeOnly, cf)
					}
					t.Conflicts = append(t.Conflicts, cf)
				}
			}
		}
	}

	view.Action = actionViewMap(t.Action)
	view.Goto = gotoViewMap(t.Goto)
	view.Conflicts = t.Conflicts
	for _, cf := range t.Conflicts {
		if cf.Kind == KindSR {
			view.SRConflicts = append(view.SRConflicts, cf)
		} else if cf.Kind == KindRR {
			view.RRConflicts = append(view.RRConflicts, cf)
		}
		if cf.MergeNew {
			view.MergeOnly = append(view.MergeOnly, cf)
		}
	}
	view.StateCount = len(groups)
	view.ConflictCellCount = countConflictCells(t.Conflicts)
	return t
}

func dedupLASources(in []LASource) []LASource {
	seen := map[string]bool{}
	out := []LASource{}
	for _, s := range in {
		k := fmt.Sprintf("%d|%s|%d|%s", s.LR1State, s.ProdID, s.Dot, s.LA)
		if !seen[k] {
			seen[k] = true
			out = append(out, s)
		}
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].LR1State != out[j].LR1State {
			return out[i].LR1State < out[j].LR1State
		}
		if out[i].ProdID != out[j].ProdID {
			return out[i].ProdID < out[j].ProdID
		}
		return out[i].Dot < out[j].Dot
	})
	return out
}

func lalrTransSymbols(gd *lalrGroup, g *Grammar) []string {
	set := map[string]bool{}
	for _, c := range gd.order {
		p := g.All[c.p]
		if c.dot < len(p.RHS) {
			set[p.RHS[c.dot]] = true
		}
	}
	return SortedStrings(set)
}

// lalrTarget returns the merged LALR state reached on symbol X from the group.
// All contributing LR(1) states with the same kernel agree on the target core.
func lalrTarget(gd *lalrGroup, X string, bs []*bState, groupOf map[int]int) (int, bool) {
	for _, sid := range gd.lr1 {
		if tid, ok := bs[sid].trans[X]; ok {
			if bs[sid].cappedTrans[X] || tid < 0 {
				return -1, true
			}
			return groupOf[tid], false
		}
	}
	return -1, false
}

// mapLR1ActionKey translates an LR(1) action identity into LALR candidate
// identity space: shift targets are mapped through the LR(0) core first
// (the LR1 target state's CoreKey is exactly the merged LALR state key).
func mapLR1ActionKey(a *Action, groupOf map[int]int, lr1 *Table) string {
	switch a.Kind {
	case ActShift:
		if a.State >= 0 && a.State < len(lr1.View.States) {
			return "shift|" + lr1.View.States[a.State].CoreKey
		}
		return a.Key
	default:
		return a.Key // reduce|prodID and accept are already identity-stable
	}
}
