package engine

import (
	"fmt"
	"sort"
)

// RawSpec mirrors the on-disk JSON layout (materials/table.json).
type RawSpec struct {
	Fields []Field `json:"fields"`
	Rows   []Row   `json:"rows"`
}

// Build validates raw table data and prepares the segment partition used
// by the exhaustive analysis. The input tables are bounded: at most 4
// fields and 12 rules, integer domain 0..1_000_000, enum domains at most
// 8 non-empty ASCII values.
func Build(raw *RawSpec) (*Spec, error) {
	if raw == nil {
		return nil, fmt.Errorf("spec is null")
	}
	if len(raw.Fields) == 0 {
		return nil, fmt.Errorf("at least one field is required")
	}
	if len(raw.Fields) > 4 {
		return nil, fmt.Errorf("at most 4 fields, got %d", len(raw.Fields))
	}
	if len(raw.Rows) > 12 {
		return nil, fmt.Errorf("at most 12 rules, got %d", len(raw.Rows))
	}
	s := &Spec{Fields: raw.Fields, Rows: raw.Rows, fieldIndex: map[string]int{}}
	ids := map[string]bool{}
	for i, f := range s.Fields {
		if f.ID == "" {
			return nil, fmt.Errorf("field %d: empty id", i)
		}
		if ids[f.ID] {
			return nil, fmt.Errorf("duplicate field id %q", f.ID)
		}
		ids[f.ID] = true
		switch f.Kind {
		case "integer":
			if f.Min < 0 || f.Max > 1_000_000 || f.Min > f.Max {
				return nil, fmt.Errorf("field %q: invalid integer domain [%d,%d]", f.ID, f.Min, f.Max)
			}
		case "enum":
			if len(f.Values) == 0 || len(f.Values) > 8 {
				return nil, fmt.Errorf("field %q: enum needs 1..8 values", f.ID)
			}
			seen := map[string]bool{}
			for _, v := range f.Values {
				if v == "" || !isASCII(v) {
					return nil, fmt.Errorf("field %q: enum values must be non-empty ASCII", f.ID)
				}
				if seen[v] {
					return nil, fmt.Errorf("field %q: duplicate enum value %q", f.ID, v)
				}
				seen[v] = true
			}
		default:
			return nil, fmt.Errorf("field %q: unknown kind %q", f.ID, f.Kind)
		}
		s.fieldIndex[f.ID] = i
	}
	// Field IDs are ordered by ASCII sorting; stable rule semantics rely on it.
	sort.SliceStable(s.Fields, func(a, b int) bool { return s.Fields[a].ID < s.Fields[b].ID })
	for i, f := range s.Fields {
		s.fieldIndex[f.ID] = i
	}

	rowIDs := map[string]bool{}
	for ri := range s.Rows {
		if s.Rows[ri].ID == "" {
			// Test fixtures (materials/cases.json) may omit ids; assign
			// stable ids while avoiding collisions with explicit ones.
			candidate := fmt.Sprintf("r%d", ri+1)
			for rowIDs[candidate] {
				candidate = candidate + "_"
			}
			s.Rows[ri].ID = candidate
		}
	}
	for _, row := range s.Rows {
		if rowIDs[row.ID] {
			return nil, fmt.Errorf("duplicate row id %q", row.ID)
		}
		rowIDs[row.ID] = true
		if row.Action == "" {
			return nil, fmt.Errorf("row %q: empty action", row.ID)
		}
		for fid, cond := range row.Conditions {
			fi, ok := s.fieldIndex[fid]
			if !ok {
				return nil, fmt.Errorf("row %q: unknown field %q", row.ID, fid)
			}
			if err := s.validateCondition(s.Fields[fi], row.ID, cond); err != nil {
				return nil, err
			}
		}
	}

	s.segs = make([][]Segment, len(s.Fields))
	for i, f := range s.Fields {
		s.segs[i] = buildSegments(f, s.Rows, s.fieldIndex)
	}
	return s, nil
}

func (s *Spec) validateCondition(f Field, rowID string, cond any) error {
	switch f.Kind {
	case "integer":
		arr, ok := cond.([]any)
		if !ok || len(arr) != 2 {
			return fmt.Errorf("row %q field %q: integer condition must be [lo,hi]", rowID, f.ID)
		}
		lo, hi, err := twoInts(arr)
		if err != nil {
			return fmt.Errorf("row %q field %q: %w", rowID, f.ID, err)
		}
		if lo > hi {
			return fmt.Errorf("row %q field %q: invalid interval [%d,%d]: lo > hi", rowID, f.ID, lo, hi)
		}
		if lo < f.Min || hi > f.Max {
			return fmt.Errorf("row %q field %q: interval [%d,%d] outside domain [%d,%d]", rowID, f.ID, lo, hi, f.Min, f.Max)
		}
	case "enum":
		arr, ok := cond.([]any)
		if !ok || len(arr) == 0 {
			return fmt.Errorf("row %q field %q: enum condition must be a non-empty list", rowID, f.ID)
		}
		seen := map[string]bool{}
		for _, v := range arr {
			sv, ok := v.(string)
			if !ok || sv == "" {
				return fmt.Errorf("row %q field %q: enum values must be non-empty strings", rowID, f.ID)
			}
			if seen[sv] {
				return fmt.Errorf("row %q field %q: duplicate enum value %q", rowID, f.ID, sv)
			}
			seen[sv] = true
			if !contains(s.EnumValues(f.ID), sv) {
				return fmt.Errorf("row %q field %q: enum value %q outside domain", rowID, f.ID, sv)
			}
		}
	}
	return nil
}

func twoInts(arr []any) (int, int, error) {
	if len(arr) != 2 {
		return 0, 0, fmt.Errorf("expected two integers")
	}
	lo, ok1 := asInt(arr[0])
	hi, ok2 := asInt(arr[1])
	if !ok1 || !ok2 {
		return 0, 0, fmt.Errorf("bounds must be integers")
	}
	return lo, hi, nil
}

// asInt accepts JSON numbers (float64) and Go integer kinds used by tests.
func asInt(v any) (int, bool) {
	switch n := v.(type) {
	case float64:
		if n != float64(int(n)) {
			return 0, false
		}
		return int(n), true
	case int:
		return n, true
	case int64:
		return int(n), true
	default:
		return 0, false
	}
}

// AsInt exposes the numeric coercion for the independent enumerator.
func AsInt(v any) (int, bool) { return asInt(v) }

func isASCII(v string) bool {
	for _, r := range v {
		if r > 127 {
			return false
		}
	}
	return true
}

func contains(list []string, v string) bool {
	for _, x := range list {
		if x == v {
			return true
		}
	}
	return false
}

// EnumValues returns the sorted enum domain for a field.
func (s *Spec) EnumValues(fid string) []string {
	fi := s.fieldIndex[fid]
	out := append([]string(nil), s.Fields[fi].Values...)
	sort.Strings(out)
	return out
}

// buildSegments partitions one field domain at every rule endpoint.
// Integer field: cuts at lo and hi+1 of every condition, producing
// disjoint closed intervals. Enum field: one singleton segment per
// domain value (at most 8).
func buildSegments(f Field, rows []Row, idx map[string]int) []Segment {
	if f.Kind == "enum" {
		vals := append([]string(nil), f.Values...)
		sort.Strings(vals)
		segs := make([]Segment, len(vals))
		for i, v := range vals {
			segs[i] = Segment{Enum: v, Vals: []string{v}}
		}
		return segs
	}
	cutSet := map[int]bool{f.Min: true, f.Max + 1: true}
	for _, row := range rows {
		cond, ok := row.Conditions[f.ID]
		if !ok {
			continue
		}
		arr := cond.([]any)
		lo, ok := asInt(arr[0])
		if !ok {
			panic(fmt.Sprintf("row condition on %q has non-integer bound", f.ID))
		}
		hi, ok := asInt(arr[1])
		if !ok {
			panic(fmt.Sprintf("row condition on %q has non-integer bound", f.ID))
		}
		cutSet[lo] = true
		cutSet[hi+1] = true
	}
	cuts := make([]int, 0, len(cutSet))
	for c := range cutSet {
		cuts = append(cuts, c)
	}
	sort.Ints(cuts)
	segs := make([]Segment, 0, len(cuts)-1)
	for i := 0; i+1 < len(cuts); i++ {
		segs = append(segs, Segment{Lo: cuts[i], Hi: cuts[i+1] - 1})
	}
	return segs
}
