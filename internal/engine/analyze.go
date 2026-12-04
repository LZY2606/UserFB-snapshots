package engine

import "sort"

// rowHits returns whether row r accepts every segment in path.
// A row accepts a segment when its condition on that field covers the
// whole segment (segments are atomic wrt. row endpoints, so coverage is
// all-or-nothing), or when the row omits the field (whole domain).
func (s *Spec) rowHits(r int, path []int) bool {
	row := s.Rows[r]
	for fi, si := range path {
		f := s.Fields[fi]
		cond, ok := row.Conditions[f.ID]
		if !ok {
			continue // omitted condition = whole field domain
		}
		seg := s.segs[fi][si]
		if f.Kind == "integer" {
			arr := cond.([]any)
			lo, _ := asInt(arr[0])
			hi, _ := asInt(arr[1])
			if seg.Lo < lo || seg.Hi > hi {
				return false
			}
		} else {
			for _, v := range cond.([]any) {
				if v.(string) == seg.Enum {
					goto nextField
				}
			}
			return false
		}
	nextField:
	}
	return true
}

// matchingRows returns the row indexes accepting the region of path.
func (s *Spec) matchingRows(path []int) []int {
	var hit []int
	for r := range s.Rows {
		if s.rowHits(r, path) {
			hit = append(hit, r)
		}
	}
	return hit
}

// minConfig returns the lexicographically smallest complete configuration
// inside a region: integer fields take the segment low bound, enum fields
// take their single value. Field order is the spec's sorted field order.
func (s *Spec) minConfig(path []int) Config {
	cfg := Config{}
	for fi, si := range path {
		f := s.Fields[fi]
		seg := s.segs[fi][si]
		if f.Kind == "integer" {
			cfg[f.ID] = seg.Lo
		} else {
			cfg[f.ID] = seg.Enum
		}
	}
	return cfg
}

func (s *Spec) witness(path []int) Witness {
	hit := s.matchingRows(path)
	ids := make([]string, len(hit))
	actionSet := map[string]bool{}
	for i, r := range hit {
		ids[i] = s.Rows[r].ID
		actionSet[s.Rows[r].Action] = true
	}
	actions := make([]string, 0, len(actionSet))
	for a := range actionSet {
		actions = append(actions, a)
	}
	sort.Strings(actions)
	return Witness{Config: s.minConfig(path), RowIDs: ids, Actions: actions}
}

// Analyze exhaustively walks every region of the rule-induced partition.
// It does not sample and never enumerates the raw Cartesian product: the
// number of visited regions is the product of per-field segment counts,
// which is bounded by the 12 rule endpoints, not by the 0..1e6 domain.
func (s *Spec) Analyze() Analysis {
	out := Analysis{Exhaustive: true, Gaps: []Finding{}, Conflicts: []Finding{}}
	path := make([]int, len(s.Fields))

	var dfs func(int)
	dfs = func(fi int) {
		if fi == len(s.Fields) {
			out.Regions++
			hit := s.matchingRows(path)
			if len(hit) == 0 {
				out.Gaps = append(out.Gaps, Finding{Kind: "gap", Witness: s.witness(path)})
				return
			}
			acts := map[string]bool{}
			for _, r := range hit {
				acts[s.Rows[r].Action] = true
			}
			if len(acts) > 1 {
				actions := make([]string, 0, len(acts))
				for a := range acts {
					actions = append(actions, a)
				}
				sort.Strings(actions)
				out.Conflicts = append(out.Conflicts, Finding{
					Kind:    "conflict",
					Witness: s.witness(path),
					Actions: actions,
				})
			}
			return
		}
		for si := range s.segs[fi] {
			path[fi] = si
			dfs(fi + 1)
		}
	}
	dfs(0)

	cells := 1
	for _, segs := range s.segs {
		cells *= len(segs)
	}
	out.Cells = cells
	return out
}

// validatePartial type-checks a partial input against the domains. Omitted
// fields are unknown (never treated as empty string or a default).
func (s *Spec) validatePartial(p PartialInput) error {
	for fid, cond := range p {
		fi, ok := s.fieldIndex[fid]
		if !ok {
			return &InputError{Field: fid, Msg: "unknown field"}
		}
		f := s.Fields[fi]
		if f.Kind == "integer" {
			if cond.EnumValues != nil || cond.IntegerRange == nil {
				return &InputError{Field: fid, Msg: "integer field requires integerRange [lo,hi]"}
			}
			lo, hi := cond.IntegerRange[0], cond.IntegerRange[1]
			if lo > hi {
				return &InputError{Field: fid, Msg: "invalid interval: lo > hi"}
			}
			if lo < f.Min || hi > f.Max {
				return &InputError{Field: fid, Msg: "value outside field domain"}
			}
		} else {
			if cond.IntegerRange != nil || len(cond.EnumValues) == 0 {
				return &InputError{Field: fid, Msg: "enum field requires a non-empty enumValues list"}
			}
			dom := map[string]bool{}
			for _, v := range f.Values {
				dom[v] = true
			}
			seen := map[string]bool{}
			for _, v := range cond.EnumValues {
				if !dom[v] {
					return &InputError{Field: fid, Msg: "enum value outside domain: " + v}
				}
				if seen[v] {
					return &InputError{Field: fid, Msg: "duplicate enum value: " + v}
				}
				seen[v] = true
			}
		}
	}
	return nil
}

// InputError marks a malformed partial input (out-of-domain or wrong type).
type InputError struct {
	Field string
	Msg   string
}

func (e *InputError) Error() string { return e.Field + ": " + e.Msg }

// AnalyzePartial restricts the exhaustive walk to regions compatible with
// the supplied fields and reports every action still reachable, whether a
// gap or conflict remains possible, and one smallest complete witness per
// outcome. Unknown fields are explored, not defaulted.
func (s *Spec) AnalyzePartial(p PartialInput) (*PartialAnalysis, error) {
	if err := s.validatePartial(p); err != nil {
		return nil, err
	}
	out := &PartialAnalysis{ActionWitnesses: []Witness{}}
	actionSeen := map[string]bool{}
	path := make([]int, len(s.Fields))

	allowed := make([][]int, len(s.Fields))
	for fi, f := range s.Fields {
		cond, known := p[f.ID]
		if !known {
			for si := range s.segs[fi] {
				allowed[fi] = append(allowed[fi], si)
			}
			continue
		}
		if f.Kind == "integer" {
			lo, hi := cond.IntegerRange[0], cond.IntegerRange[1]
			for si, seg := range s.segs[fi] {
				if seg.Hi >= lo && seg.Lo <= hi {
					allowed[fi] = append(allowed[fi], si)
				}
			}
		} else {
			want := map[string]bool{}
			for _, v := range cond.EnumValues {
				want[v] = true
			}
			for si, seg := range s.segs[fi] {
				if want[seg.Enum] {
					allowed[fi] = append(allowed[fi], si)
				}
			}
		}
	}

	var dfs func(int)
	dfs = func(fi int) {
		if fi == len(s.Fields) {
			out.Regions++
			hit := s.matchingRows(path)
			if len(hit) == 0 {
				out.GapPossible = true
				if out.GapWitness == nil {
					w := s.witness(path)
					out.GapWitness = &w
				}
				return
			}
			acts := map[string]bool{}
			for _, r := range hit {
				acts[s.Rows[r].Action] = true
			}
			if len(acts) > 1 {
				out.ConflictPossible = true
				if out.ConflictWitness == nil {
					w := s.witness(path)
					out.ConflictWitness = &w
				}
			}
			for _, r := range hit {
				a := s.Rows[r].Action
				if !actionSeen[a] {
					actionSeen[a] = true
					out.ActionWitnesses = append(out.ActionWitnesses, s.witness(path))
				}
			}
			return
		}
		for _, si := range allowed[fi] {
			path[fi] = si
			dfs(fi + 1)
		}
	}
	dfs(0)

	for a := range actionSeen {
		out.PossibleActions = append(out.PossibleActions, a)
	}
	sort.Strings(out.PossibleActions)
	return out, nil
}

// Matches evaluates one complete configuration and returns the hit rows.
// Used by the UI "witness" drill-down and by cross-checks.
func (s *Spec) Matches(cfg Config) ([]string, error) {
	path := make([]int, len(s.Fields))
	for fi, f := range s.Fields {
		v, ok := cfg[f.ID]
		if !ok {
			return nil, &InputError{Field: f.ID, Msg: "missing value in complete configuration"}
		}
		if f.Kind == "integer" {
			n, ok := v.(float64)
			if !ok {
				if iv, ok2 := v.(int); ok2 {
					n = float64(iv)
				} else {
					return nil, &InputError{Field: f.ID, Msg: "expected integer"}
				}
			}
			if n != float64(int(n)) || int(n) < f.Min || int(n) > f.Max {
				return nil, &InputError{Field: f.ID, Msg: "integer outside domain"}
			}
			idx := -1
			for si, seg := range s.segs[fi] {
				if seg.Lo <= int(n) && int(n) <= seg.Hi {
					idx = si
					break
				}
			}
			if idx < 0 {
				return nil, &InputError{Field: f.ID, Msg: "outside partition"}
			}
			path[fi] = idx
		} else {
			sv, ok := v.(string)
			if !ok {
				return nil, &InputError{Field: f.ID, Msg: "expected enum string"}
			}
			idx := -1
			for si, seg := range s.segs[fi] {
				if seg.Enum == sv {
					idx = si
					break
				}
			}
			if idx < 0 {
				return nil, &InputError{Field: f.ID, Msg: "enum value outside domain"}
			}
			path[fi] = idx
		}
	}
	hit := s.matchingRows(path)
	ids := make([]string, len(hit))
	for i, r := range hit {
		ids[i] = s.Rows[r].ID
	}
	return ids, nil
}
