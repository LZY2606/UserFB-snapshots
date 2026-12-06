package analyze

import (
	"encoding/json"
	"math/big"
	"sort"
)

// WitnessView is a complete-config witness with the concrete rows it hits.
type WitnessView struct {
	Values     []any          `json:"values"` // config values in sorted field order
	Config     map[string]any `json:"config"` // field id -> value
	RowIndexes []int          `json:"rowIndexes"`
	Actions    []string       `json:"actions"` // distinct actions at this config, ASCII sorted
	Rows       []RowView      `json:"rows"`    // actual matching rows
	RegionSize string         `json:"regionSize"`
}

// CompactWitness is one atomic-region witness in the exhaustive ordered list.
type CompactWitness struct {
	Values     []any    `json:"values"`
	RowIndexes []int    `json:"rowIndexes"`
	Actions    []string `json:"actions"`
	RegionSize string   `json:"regionSize"`
}

// RowView is a serializable row with conditions in bare shorthand.
type RowView struct {
	RowIndex   int            `json:"rowIndex"`
	ID         string         `json:"id"`
	Action     string         `json:"action"`
	Conditions map[string]any `json:"conditions"`
}

// Summary holds exhaustive counts over rule-induced regions.
type Summary struct {
	Fields            int    `json:"fields"`
	Rows              int    `json:"rows"`
	CellSegments      []int  `json:"cellSegments"`  // atomic segments per sorted field
	AtomicRegions     int    `json:"atomicRegions"` // product of cellSegments
	GapRegions        int    `json:"gapRegions"`
	ConflictRegions   int    `json:"conflictRegions"`
	SameActionRegions int    `json:"sameActionRegions"`
	SingleRowRegions  int    `json:"singleRowRegions"`
	TotalConfigs      string `json:"totalConfigs"`
	GapConfigs        string `json:"gapConfigs"`
	ConflictConfigs   string `json:"conflictConfigs"`
	SameActionConfigs string `json:"sameActionConfigs"`
	SingleRowConfigs  string `json:"singleRowConfigs"`
}

// CrossCheck is the independent brute-force enumeration verdict.
type CrossCheck struct {
	Method        string   `json:"method"`
	Eligible      bool     `json:"eligible"`
	Reason        string   `json:"reason,omitempty"`
	DomainConfigs int64    `json:"domainConfigs"`
	Enumerated    int64    `json:"enumerated"`
	Consistent    bool     `json:"consistent"`
	Checks        []string `json:"checks"`
}

// PartialCross is the brute-force check restricted to partial extensions.
type PartialCross struct {
	Eligible         bool     `json:"eligible"`
	Reason           string   `json:"reason,omitempty"`
	ExtensionConfigs int64    `json:"extensionConfigs"`
	Enumerated       int64    `json:"enumerated"`
	Consistent       bool     `json:"consistent"`
	Checks           []string `json:"checks"`
}

// PartialReport answers the partial-input question.
type PartialReport struct {
	Partial          map[string]any `json:"partial"`
	KnownFields      []string       `json:"knownFields"`
	UnknownFields    []string       `json:"unknownFields"`
	PossibleActions  []string       `json:"possibleActions"`
	GapPossible      bool           `json:"gapPossible"`
	ConflictPossible bool           `json:"conflictPossible"`
	GapWitness       *WitnessView   `json:"gapWitness"`
	ConflictWitness  *WitnessView   `json:"conflictWitness"`
	ExtensionRegions int            `json:"extensionRegions"`
	ExtensionConfigs string         `json:"extensionConfigs"`
	GapRegions       int            `json:"gapRegions"`
	ConflictRegions  int            `json:"conflictRegions"`
	CrossCheck       *PartialCross  `json:"crossCheck,omitempty"`
}

// Report is the full review result.
type Report struct {
	OK                  bool             `json:"ok"`
	Table               Table            `json:"table"`
	Summary             Summary          `json:"summary"`
	MinGap              *WitnessView     `json:"minGap"`
	MinConflict         *WitnessView     `json:"minConflict"`
	GapWitnesses        []CompactWitness `json:"gapWitnesses"`
	ConflictWitnesses   []CompactWitness `json:"conflictWitnesses"`
	SameActionWitnesses []CompactWitness `json:"sameActionWitnesses"`
	Partial             *PartialReport   `json:"partial,omitempty"`
	CrossCheck          *CrossCheck      `json:"crossCheck"`
}

// cell is one atomic segment of one field's domain. Membership of every row
// condition is uniform inside a cell because all interval endpoints (and
// endpoint+1 half-open boundaries) are collected as breakpoints.
type cell struct {
	integer bool
	lo, hi  int64 // integer closed segment [lo, hi]
	enumVal string
	rep     any // lexicographically smallest concrete value in the cell
	size    *big.Int
}

// Region is one tuple of cells across all fields.
type Region struct {
	values  []any
	size    *big.Int
	matched []int
	actions []string
	kind    string // gap | conflict | same | single
}

type engine struct {
	t *Table // normalized, fields sorted by ID
}

// Review validates and analyzes a table. When partialRaw is non-nil the
// partial-input analysis is attached to the report.
func Review(tbl Table, partialRaw map[string]json.RawMessage) (*Report, []Issue) {
	if issues := Validate(&tbl); len(issues) > 0 {
		return nil, issues
	}
	norm := normalize(&tbl)
	e := &engine{t: norm}

	baseCells := e.baseCells()
	rep := &Report{
		OK:                  true,
		Table:               *norm,
		GapWitnesses:        []CompactWitness{},
		ConflictWitnesses:   []CompactWitness{},
		SameActionWitnesses: []CompactWitness{},
		CrossCheck:          &CrossCheck{Method: "independent-brute-force-cartesian-enumeration", Checks: []string{}},
	}
	rep.Summary.Fields = len(norm.Fields)
	rep.Summary.Rows = len(norm.Rows)
	for _, cs := range baseCells {
		rep.Summary.CellSegments = append(rep.Summary.CellSegments, len(cs))
	}

	gapConfigs := big.NewInt(0)
	conflictConfigs := big.NewInt(0)
	sameConfigs := big.NewInt(0)
	singleConfigs := big.NewInt(0)
	// Total concrete configs = product over fields of the field domain size;
	// within a field the atomic segments partition the domain, so sum their
	// sizes first and multiply the per-field totals across fields.
	totalConfigs := big.NewInt(1)
	for _, cs := range baseCells {
		fieldTotal := big.NewInt(0)
		for _, c := range cs {
			fieldTotal.Add(fieldTotal, c.size)
		}
		totalConfigs.Mul(totalConfigs, fieldTotal)
	}

	e.walk(baseCells, func(r *Region) {
		rep.Summary.AtomicRegions++
		switch r.kind {
		case "gap":
			rep.Summary.GapRegions++
			gapConfigs.Add(gapConfigs, r.size)
			if rep.MinGap == nil {
				rep.MinGap = e.witnessView(r)
			}
			rep.GapWitnesses = append(rep.GapWitnesses, e.compact(r))
		case "conflict":
			rep.Summary.ConflictRegions++
			conflictConfigs.Add(conflictConfigs, r.size)
			if rep.MinConflict == nil {
				rep.MinConflict = e.witnessView(r)
			}
			rep.ConflictWitnesses = append(rep.ConflictWitnesses, e.compact(r))
		case "same":
			rep.Summary.SameActionRegions++
			sameConfigs.Add(sameConfigs, r.size)
			rep.SameActionWitnesses = append(rep.SameActionWitnesses, e.compact(r))
		case "single":
			rep.Summary.SingleRowRegions++
			singleConfigs.Add(singleConfigs, r.size)
		}
	})

	rep.Summary.TotalConfigs = totalConfigs.String()
	rep.Summary.GapConfigs = gapConfigs.String()
	rep.Summary.ConflictConfigs = conflictConfigs.String()
	rep.Summary.SameActionConfigs = sameConfigs.String()
	rep.Summary.SingleRowConfigs = singleConfigs.String()

	rep.CrossCheck = bruteFullCheck(norm, rep)

	if partialRaw != nil {
		pr, issues := e.reviewPartial(partialRaw, baseCells)
		if len(issues) > 0 {
			return nil, issues
		}
		rep.Partial = pr
	}
	return rep, nil
}

// baseCells builds the atomic segment list for every sorted field.
func (e *engine) baseCells() [][]*cell {
	cellsPerField := make([][]*cell, len(e.t.Fields))
	for fi, f := range e.t.Fields {
		if f.Kind == KindInteger {
			cellsPerField[fi] = e.integerCells(f)
		} else {
			cs := make([]*cell, 0, len(f.Values))
			for _, v := range f.Values {
				cs = append(cs, &cell{
					enumVal: v, rep: v, size: big.NewInt(1),
				})
			}
			cellsPerField[fi] = cs
		}
	}
	return cellsPerField
}

func (e *engine) integerCells(f Field) []*cell {
	breakpoints := map[int64]bool{*f.Min: true, *f.Max + 1: true}
	for _, r := range e.t.Rows {
		if c, ok := r.Conditions[f.ID]; ok && c.Interval != nil {
			breakpoints[c.Interval[0]] = true
			breakpoints[c.Interval[1]+1] = true
		}
	}
	b := make([]int64, 0, len(breakpoints))
	for x := range breakpoints {
		b = append(b, x)
	}
	sort.Slice(b, func(i, j int) bool { return b[i] < b[j] })
	cs := make([]*cell, 0, len(b)-1)
	for i := 0; i+1 < len(b); i++ {
		lo, hi := b[i], b[i+1]-1
		cs = append(cs, &cell{
			integer: true, lo: lo, hi: hi,
			rep: lo, size: big.NewInt(b[i+1] - b[i]),
		})
	}
	return cs
}

// walk enumerates the cell Cartesian product in lexicographic field order
// (fields sorted by ID, cells sorted by their smallest concrete value).
func (e *engine) walk(cellsPerField [][]*cell, visit func(*Region)) {
	chosen := make([]*cell, 0, len(e.t.Fields))
	var dfs func(fi int)
	dfs = func(fi int) {
		if fi == len(e.t.Fields) {
			visit(e.buildRegion(chosen))
			return
		}
		for _, c := range cellsPerField[fi] {
			chosen = append(chosen, c)
			dfs(fi + 1)
			chosen = chosen[:len(chosen)-1]
		}
	}
	dfs(0)
}

func (e *engine) buildRegion(chosen []*cell) *Region {
	r := &Region{
		values:  make([]any, len(chosen)),
		size:    big.NewInt(1),
		matched: []int{},
		actions: []string{},
	}
	for i, c := range chosen {
		r.values[i] = c.rep
		r.size.Mul(r.size, c.size)
	}
	actionSet := map[string]bool{}
	for ri, row := range e.t.Rows {
		if e.rowMatchesCells(row, chosen) {
			r.matched = append(r.matched, ri)
			actionSet[row.Action] = true
		}
	}
	r.actions = make([]string, 0, len(actionSet))
	for a := range actionSet {
		r.actions = append(r.actions, a)
	}
	sort.Strings(r.actions)
	switch {
	case len(r.matched) == 0:
		r.kind = "gap"
	case len(r.actions) >= 2:
		r.kind = "conflict"
	case len(r.matched) >= 2:
		r.kind = "same"
	default:
		r.kind = "single"
	}
	return r
}

// rowMatchesCells reports whether the row matches every atomic cell. Because
// cells are cut at every interval boundary, testing the cell representative
// is equivalent to testing the whole cell.
func (e *engine) rowMatchesCells(row Row, chosen []*cell) bool {
	for fi, f := range e.t.Fields {
		c := chosen[fi]
		cond, constrained := row.Conditions[f.ID]
		if !constrained {
			continue // omitted condition = whole domain
		}
		if f.Kind == KindInteger {
			if cond.Interval == nil {
				return false
			}
			v, _ := c.rep.(int64)
			if v < cond.Interval[0] || v > cond.Interval[1] {
				return false
			}
		} else {
			v, _ := c.rep.(string)
			if !containsString(cond.Enum, v) {
				return false
			}
		}
	}
	return true
}

func copyAny(xs []any) []any {
	out := make([]any, len(xs))
	copy(out, xs)
	return out
}

func copyInts(xs []int) []int {
	out := make([]int, len(xs))
	copy(out, xs)
	return out
}

func copyStrings(xs []string) []string {
	out := make([]string, len(xs))
	copy(out, xs)
	return out
}

func (e *engine) witnessView(r *Region) *WitnessView {
	w := &WitnessView{
		Values:     copyAny(r.values),
		Config:     map[string]any{},
		RowIndexes: copyInts(r.matched),
		Actions:    copyStrings(r.actions),
		Rows:       make([]RowView, 0, len(r.matched)),
		RegionSize: r.size.String(),
	}
	for i, f := range e.t.Fields {
		w.Config[f.ID] = r.values[i]
	}
	for _, ri := range r.matched {
		w.Rows = append(w.Rows, e.rowView(ri))
	}
	return w
}

func (e *engine) compact(r *Region) CompactWitness {
	return CompactWitness{
		Values:     copyAny(r.values),
		RowIndexes: copyInts(r.matched),
		Actions:    copyStrings(r.actions),
		RegionSize: r.size.String(),
	}
}

func (e *engine) rowView(ri int) RowView {
	row := e.t.Rows[ri]
	conds := map[string]any{}
	for fid, c := range row.Conditions {
		conds[fid] = c.Bare()
	}
	return RowView{RowIndex: ri, ID: row.ID, Action: row.Action, Conditions: conds}
}

func (e *engine) reviewPartial(raw map[string]json.RawMessage, baseCells [][]*cell) (*PartialReport, []Issue) {
	parsed, issues := ParsePartial(raw, e.t.Fields)
	if len(issues) > 0 {
		return nil, issues
	}

	cellsPerField := make([][]*cell, len(e.t.Fields))
	pr := &PartialReport{
		Partial:          map[string]any{},
		KnownFields:      []string{},
		UnknownFields:    []string{},
		PossibleActions:  []string{},
		ExtensionRegions: 0,
		GapRegions:       0,
		CrossCheck:       &PartialCross{Checks: []string{}},
	}
	for _, f := range e.t.Fields {
		if v, known := parsed[f.ID]; known {
			pr.KnownFields = append(pr.KnownFields, f.ID)
			pr.Partial[f.ID] = v
			if f.Kind == KindInteger {
				x, _ := v.(int64)
				cellsPerField[fieldIndex(e.t.Fields, f.ID)] = []*cell{{
					integer: true, lo: x, hi: x, rep: x, size: big.NewInt(1),
				}}
			} else {
				s, _ := v.(string)
				cellsPerField[fieldIndex(e.t.Fields, f.ID)] = []*cell{{
					enumVal: s, rep: s, size: big.NewInt(1),
				}}
			}
		} else {
			pr.UnknownFields = append(pr.UnknownFields, f.ID)
			cellsPerField[fieldIndex(e.t.Fields, f.ID)] = baseCells[fieldIndex(e.t.Fields, f.ID)]
		}
	}
	actionSet := map[string]bool{}
	extConfigs := big.NewInt(1)
	for _, cs := range cellsPerField {
		fieldTotal := big.NewInt(0)
		for _, c := range cs {
			fieldTotal.Add(fieldTotal, c.size)
		}
		extConfigs.Mul(extConfigs, fieldTotal)
	}

	e.walk(cellsPerField, func(r *Region) {
		pr.ExtensionRegions++
		for _, a := range r.actions {
			actionSet[a] = true
		}
		switch r.kind {
		case "gap":
			pr.GapRegions++
			pr.GapPossible = true
			if pr.GapWitness == nil {
				pr.GapWitness = e.witnessView(r)
			}
		case "conflict":
			pr.ConflictPossible = true
			if pr.ConflictWitness == nil {
				pr.ConflictWitness = e.witnessView(r)
			}
		}
	})
	for a := range actionSet {
		pr.PossibleActions = append(pr.PossibleActions, a)
	}
	sort.Strings(pr.PossibleActions)
	pr.ExtensionConfigs = extConfigs.String()
	pr.CrossCheck = brutePartialCheck(e.t, parsed, pr)
	return pr, nil
}

func fieldIndex(fields []Field, id string) int {
	for i, f := range fields {
		if f.ID == id {
			return i
		}
	}
	return -1
}
