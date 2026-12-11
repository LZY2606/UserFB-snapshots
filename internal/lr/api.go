package lr

import (
	"fmt"
	"sort"
	"strings"
)

// ItemDTO is one rendered LR(1) item.
type ItemDTO struct {
	RuleID    string   `json:"ruleId"`
	LHS       string   `json:"lhs"`
	Rhs       []string `json:"rhs"`
	Dot       int      `json:"dot"`
	Lookahead string   `json:"lookahead"`
	Text      string   `json:"text"`
}

// OriginDTO traces an LALR lookahead/action back to the canonical
// LR(1) state and the exact item (production + lookahead) it came from.
type OriginDTO struct {
	StateID   int    `json:"stateId"`
	RuleID    string `json:"ruleId"`
	Dot       int    `json:"dot"`
	Lookahead string `json:"lookahead"`
}

// LookaheadOrigin groups one LALR lookahead with all its origins.
type LookaheadOrigin struct {
	Lookahead string      `json:"lookahead"`
	Origins   []OriginDTO `json:"origins"`
}

// MergedItemDTO is an item inside an LALR state where every lookahead
// carries its canonical-state provenance.
type MergedItemDTO struct {
	RuleID     string            `json:"ruleId"`
	LHS        string            `json:"lhs"`
	Rhs        []string          `json:"rhs"`
	Dot        int               `json:"dot"`
	Text       string            `json:"text"`
	Lookaheads []LookaheadOrigin `json:"lookaheads"`
}

// ActionDTO is one candidate action in a table cell.
type ActionDTO struct {
	Kind     string      `json:"kind"` // "shift" | "reduce" | "accept"
	Target   int         `json:"target,omitempty"`
	RuleID   string      `json:"ruleId,omitempty"`
	Text     string      `json:"text"`
	Identity string      `json:"identity"`
	Origins  []OriginDTO `json:"origins,omitempty"`
}

// ConflictDTO is one competing action pair with its classification.
type ConflictDTO struct {
	Type            string    `json:"type"` // "shift-reduce" | "reduce-reduce"
	Inherent        bool      `json:"inherent"`
	MergeIntroduced bool      `json:"mergeIntroduced"`
	Symbol          string    `json:"symbol"`
	StateID         int       `json:"stateId"`
	ActionA         ActionDTO `json:"actionA"`
	ActionB         ActionDTO `json:"actionB"`
}

// CellDTO is a table cell keeping the full candidate set.
type CellDTO struct {
	Symbol    string        `json:"symbol"`
	Actions   []ActionDTO   `json:"actions"`
	Conflicts []ConflictDTO `json:"conflicts"`
}

// RowDTO is one state row of a table.
type RowDTO struct {
	StateID int       `json:"stateId"`
	Entries []CellDTO `json:"entries"`
	Goto    []GotoDTO `json:"goto"`
}

// GotoDTO is one GOTO entry.
type GotoDTO struct {
	Symbol string `json:"symbol"`
	Target int    `json:"target"`
}

// StateDTO is one canonical LR(1) item set.
type StateDTO struct {
	ID          int       `json:"id"`
	Fingerprint string    `json:"fingerprint"`
	CoreKey     string    `json:"coreKey"`
	Items       []ItemDTO `json:"items"`
	Transitions []GotoDTO `json:"transitions"`
	MergedInto  int       `json:"mergedInto"`
}

// LALRStateDTO is one merged state with traced lookaheads.
type LALRStateDTO struct {
	ID              int             `json:"id"`
	Fingerprint     string          `json:"fingerprint"`
	CanonicalStates []int           `json:"canonicalStates"`
	Items           []MergedItemDTO `json:"items"`
}

// TableDTO is a serialized ACTION/GOTO table.
type TableDTO struct {
	Rows              []RowDTO      `json:"rows"`
	Conflicts         []ConflictDTO `json:"conflicts"`
	ShiftReduceCount  int           `json:"shiftReduceCount"`
	ReduceReduceCount int           `json:"reduceReduceCount"`
	MergeOnlyCount    int           `json:"mergeOnlyCount"`
	HasConflicts      bool          `json:"hasConflicts"`
}

// BuildResult is the full response of /api/build.
type BuildResult struct {
	OK              bool           `json:"ok"`
	Error           string         `json:"error,omitempty"`
	Terminals       []string       `json:"terminals"`
	Nonterminals    []string       `json:"nonterminals"`
	Start           string         `json:"start"`
	Rules           []Rule         `json:"rules"`
	Nullable        []string       `json:"nullable"`
	Incomplete      bool           `json:"incomplete"`
	StateLimit      int            `json:"stateLimit"`
	CanonicalStates []StateDTO     `json:"canonicalStates"`
	CanonicalTable  TableDTO       `json:"canonicalTable"`
	LALRStates      []LALRStateDTO `json:"lalrStates"`
	LALRTable       TableDTO       `json:"lalrTable"`
}

func (gi *grammarIndex) renderItem(it item) ItemDTO {
	r := gi.g.Rules[it.rule]
	return ItemDTO{
		RuleID:    r.ID,
		LHS:       r.LHS,
		Rhs:       stringsOrEmpty(r.Rhs),
		Dot:       it.dot,
		Lookahead: it.la,
		Text:      renderDot(r, it.dot) + ", " + it.la,
	}
}

// stringsOrEmpty guarantees an empty (e.g. epsilon) Rhs serializes as
// [] rather than null.
func stringsOrEmpty(in []string) []string {
	out := append([]string{}, in...)
	if out == nil {
		out = []string{}
	}
	return out
}

func rulesOrEmpty(in []Rule) []Rule {
	out := append([]Rule{}, in...)
	for i := range out {
		out[i].Rhs = stringsOrEmpty(out[i].Rhs)
	}
	return out
}

func renderDot(r Rule, dot int) string {
	parts := []string{r.LHS, "->"}
	if len(r.Rhs) == 0 {
		parts = append(parts, "· ε")
	} else {
		for i, s := range r.Rhs {
			if i == dot {
				parts = append(parts, "·")
			}
			parts = append(parts, s)
		}
		if dot == len(r.Rhs) {
			parts = append(parts, "·")
		}
	}
	return strings.Join(parts, " ")
}

// canonicalFingerprint is the numbering-independent identity of a
// canonical state: the sorted full LR(1) item set keyed by rule id.
func (gi *grammarIndex) canonicalFingerprint(items []item) string {
	var parts []string
	for _, it := range items {
		parts = append(parts, fmt.Sprintf("%s:%d:%s", gi.g.Rules[it.rule].ID, it.dot, it.la))
	}
	sort.Strings(parts)
	return strings.Join(parts, "|")
}

// coreFingerprint is the LR(0)-core identity used for LALR states and
// conflict-choice persistence.
func (gi *grammarIndex) coreFingerprint(items []item) string {
	var parts []string
	for _, it := range items {
		if it.dot > 0 || it.rule == gi.augRuleIndex {
			parts = append(parts, fmt.Sprintf("%s:%d", gi.g.Rules[it.rule].ID, it.dot))
		}
	}
	sort.Strings(parts)
	return strings.Join(parts, "|")
}

func (gi *grammarIndex) originDTO(o origin) OriginDTO {
	return OriginDTO{
		StateID:   o.stateID,
		RuleID:    gi.g.Rules[o.item.rule].ID,
		Dot:       o.item.dot,
		Lookahead: o.item.la,
	}
}

func (gi *grammarIndex) actionDTO(a *tableAction, fingerprints map[int]string) ActionDTO {
	dto := ActionDTO{
		Identity: gi.actionIdentity(a, fingerprints),
	}
	for _, o := range a.origins {
		dto.Origins = append(dto.Origins, gi.originDTO(o))
	}
	switch a.kind {
	case actShift:
		dto.Kind = "shift"
		dto.Target = a.target
		dto.Text = fmt.Sprintf("shift %d", a.target)
	case actReduce:
		r := gi.g.Rules[a.ruleIdx]
		dto.Kind = "reduce"
		dto.RuleID = r.ID
		dto.Text = fmt.Sprintf("reduce %s (%s)", r.ID, renderDot(r, len(r.Rhs)))
	case actAccept:
		dto.Kind = "accept"
		dto.Text = "accept"
	}
	return dto
}

func (gi *grammarIndex) conflictDTO(pc pairConflict, stateID int, sym string, fps map[int]string) ConflictDTO {
	return ConflictDTO{
		Type:            pc.typ,
		Inherent:        pc.inherent,
		MergeIntroduced: !pc.inherent,
		Symbol:          sym,
		StateID:         stateID,
		ActionA:         gi.actionDTO(pc.a, fps),
		ActionB:         gi.actionDTO(pc.b, fps),
	}
}

func (gi *grammarIndex) tableDTO(t *lrTable, fps map[int]string) TableDTO {
	dto := TableDTO{Rows: []RowDTO{}, Conflicts: []ConflictDTO{}}
	for _, sid := range sortedIntKeys(t.actionCells) {
		row := RowDTO{StateID: sid, Entries: []CellDTO{}, Goto: []GotoDTO{}}
		for _, sym := range sortedStringKeys(t.actionCells[sid]) {
			cell := t.actionCells[sid][sym]
			entry := CellDTO{Symbol: sym, Actions: []ActionDTO{}, Conflicts: []ConflictDTO{}}
			for _, k := range sortedStringKeys(cell.actions) {
				entry.Actions = append(entry.Actions, gi.actionDTO(cell.actions[k], fps))
			}
			for _, pc := range cellPairs(cell) {
				cdto := gi.conflictDTO(pc, sid, sym, fps)
				entry.Conflicts = append(entry.Conflicts, cdto)
				dto.Conflicts = append(dto.Conflicts, cdto)
			}
			row.Entries = append(row.Entries, entry)
		}
		for _, sym := range sortedStringKeys(t.gotoTable[sid]) {
			row.Goto = append(row.Goto, GotoDTO{Symbol: sym, Target: t.gotoTable[sid][sym]})
		}
		dto.Rows = append(dto.Rows, row)
	}
	for _, c := range dto.Conflicts {
		if c.Type == "shift-reduce" {
			dto.ShiftReduceCount++
		} else {
			dto.ReduceReduceCount++
		}
		if c.MergeIntroduced {
			dto.MergeOnlyCount++
		}
	}
	dto.HasConflicts = len(dto.Conflicts) > 0
	return dto
}

// Build runs the whole pipeline for one grammar and returns the
// serializable result. Validation errors are returned as a BuildResult
// with ok=false and a message rather than a Go error, to suit the API.
func Build(g *Grammar) (*BuildResult, error) {
	gi, err := g.prepare()
	if err != nil {
		return &BuildResult{OK: false, Error: err.Error()}, nil
	}
	m := gi.buildMachine()

	canonFPS := map[int]string{}
	canonCore := map[int]string{}
	for _, s := range m.states {
		canonFPS[s.id] = gi.canonicalFingerprint(s.items)
		canonCore[s.id] = gi.coreFingerprint(s.items)
	}
	canon := gi.buildCanonicalTable(m)
	canonDTO := gi.tableDTO(canon, canonFPS)

	lalr := gi.buildLALR(m, canon)
	lalrFPS := map[int]string{}
	for merged := range lalr.groups {
		// The core fingerprint is identical for every member state.
		lalrFPS[merged] = canonCore[lalr.groups[merged][0]]
	}
	lalrDTO := gi.tableDTO(lalr.table, lalrFPS)

	res := &BuildResult{
		OK:              true,
		Terminals:       append([]string{}, g.Terminals...),
		Nonterminals:    append([]string{}, g.Nonterminals...),
		Start:           g.Start,
		Rules:           rulesOrEmpty(g.Rules),
		Incomplete:      m.incomplete,
		StateLimit:      MaxStates,
		Nullable:        []string{},
		CanonicalStates: []StateDTO{},
		CanonicalTable:  canonDTO,
		LALRStates:      []LALRStateDTO{},
		LALRTable:       lalrDTO,
	}
	for _, nt := range sortedStrings(gi.nullable) {
		if nt != gi.augStart {
			res.Nullable = append(res.Nullable, nt)
		}
	}

	stateMerged := map[int]int{}
	for merged, ids := range lalr.groups {
		for _, sid := range ids {
			stateMerged[sid] = merged
		}
	}
	for _, s := range m.states {
		sdto := StateDTO{
			ID:          s.id,
			Fingerprint: canonFPS[s.id],
			CoreKey:     canonCore[s.id],
			Items:       []ItemDTO{},
			Transitions: []GotoDTO{},
			MergedInto:  stateMerged[s.id],
		}
		for _, it := range s.items {
			sdto.Items = append(sdto.Items, gi.renderItem(it))
		}
		for _, sym := range sortedStringKeys(s.trans) {
			sdto.Transitions = append(sdto.Transitions, GotoDTO{Symbol: sym, Target: s.trans[sym]})
		}
		res.CanonicalStates = append(res.CanonicalStates, sdto)
	}

	for merged, ids := range lalr.groups {
		ldto := LALRStateDTO{
			ID:              merged,
			Fingerprint:     lalrFPS[merged],
			CanonicalStates: append([]int(nil), ids...),
			Items:           []MergedItemDTO{},
		}
		for _, mi := range lalr.mergedItems[merged] {
			r := gi.g.Rules[mi.ruleIdx]
			mdto := MergedItemDTO{
				RuleID:     r.ID,
				LHS:        r.LHS,
				Rhs:        stringsOrEmpty(r.Rhs),
				Dot:        mi.dot,
				Text:       renderDot(r, mi.dot),
				Lookaheads: []LookaheadOrigin{},
			}
			for _, la := range sortedStringKeys(mi.lookaheads) {
				lo := LookaheadOrigin{Lookahead: la, Origins: []OriginDTO{}}
				for _, o := range mi.lookaheads[la] {
					lo.Origins = append(lo.Origins, gi.originDTO(o))
				}
				mdto.Lookaheads = append(mdto.Lookaheads, lo)
			}
			ldto.Items = append(ldto.Items, mdto)
		}
		res.LALRStates = append(res.LALRStates, ldto)
	}
	return res, nil
}
