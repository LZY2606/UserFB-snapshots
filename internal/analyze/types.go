// Package analyze implements the exhaustive decision-table review core.
//
// A table is a conjunction of per-field conditions: integer closed intervals
// and enum value sets. Rows have no priority. The analysis never samples:
// every rule-induced atomic region of the configuration space is enumerated
// after coordinate compression of interval endpoints / enum values.
// A second, independent brute-force Cartesian enumerator over concrete small
// domains is used only to cross-check the region analysis.
package analyze

import (
	"bytes"
	"encoding/json"
	"fmt"
	"sort"
	"strconv"
	"strings"
)

const (
	KindInteger = "integer"
	KindEnum    = "enum"

	MaxFields       = 4
	MaxRows         = 12
	MaxEnumValues   = 8
	MaxIntegerBound = 1_000_000
	BruteLimit      = 200_000 // max concrete configs for the independent enumeration check
	MaxRequestBody  = 4 << 20
)

// Field describes one input dimension and its closed domain.
type Field struct {
	ID     string   `json:"id"`
	Kind   string   `json:"kind"`
	Min    *int64   `json:"min,omitempty"`
	Max    *int64   `json:"max,omitempty"`
	Values []string `json:"values,omitempty"`
}

// Condition is one field constraint. Exactly one of Interval / Enum is set.
// JSON accepts the bundled shorthand: a bare [lo, hi] number array for an
// integer field or a bare ["a", "b"] string array for an enum field, as well
// as explicit {"interval": [...]} / {"enum": [...]}.
type Condition struct {
	Interval *[2]int64 `json:"interval,omitempty"`
	Enum     []string  `json:"enum,omitempty"`
}

// UnmarshalJSON implements the bare-array and object condition forms.
func (c *Condition) UnmarshalJSON(b []byte) error {
	dec := json.NewDecoder(bytes.NewReader(b))
	dec.UseNumber()
	var raw any
	if err := dec.Decode(&raw); err != nil {
		return err
	}
	switch v := raw.(type) {
	case []any:
		if len(v) == 0 {
			return fmt.Errorf("condition array is empty; omit the field for the whole domain")
		}
		if _, ok := v[0].(json.Number); ok {
			if len(v) != 2 {
				return fmt.Errorf("integer interval must be exactly [lo, hi], got %d entries", len(v))
			}
			lo, err := integerFromNumber(v[0])
			if err != nil {
				return fmt.Errorf("interval lower bound: %w", err)
			}
			hi, err := integerFromNumber(v[1])
			if err != nil {
				return fmt.Errorf("interval upper bound: %w", err)
			}
			c.Interval = &[2]int64{lo, hi}
			return nil
		}
		vals := make([]string, 0, len(v))
		for i, e := range v {
			s, ok := e.(string)
			if !ok {
				return fmt.Errorf("enum condition entry %d must be a string", i)
			}
			vals = append(vals, s)
		}
		c.Enum = vals
		return nil
	case map[string]any:
		if iv, ok := v["interval"]; ok {
			arr, ok := iv.([]any)
			if !ok || len(arr) != 2 {
				return fmt.Errorf("interval must be [lo, hi]")
			}
			lo, err := integerFromNumber(arr[0])
			if err != nil {
				return fmt.Errorf("interval lower bound: %w", err)
			}
			hi, err := integerFromNumber(arr[1])
			if err != nil {
				return fmt.Errorf("interval upper bound: %w", err)
			}
			c.Interval = &[2]int64{lo, hi}
		}
		if ev, ok := v["enum"]; ok {
			arr, ok := ev.([]any)
			if !ok {
				return fmt.Errorf("enum must be a string array")
			}
			vals := make([]string, 0, len(arr))
			for _, e := range arr {
				s, ok := e.(string)
				if !ok {
					return fmt.Errorf("enum condition entries must be strings")
				}
				vals = append(vals, s)
			}
			c.Enum = vals
		}
		if c.Interval == nil && c.Enum == nil {
			return fmt.Errorf("condition object needs interval or enum")
		}
		return nil
	default:
		return fmt.Errorf("condition must be an array or object")
	}
}

// Bare renders the condition in the bundled shorthand shape.
func (c Condition) Bare() any {
	if c.Interval != nil {
		return []int64{c.Interval[0], c.Interval[1]}
	}
	if c.Enum != nil {
		out := make([]string, len(c.Enum))
		copy(out, c.Enum)
		return out
	}
	return nil
}

func integerFromNumber(v any) (int64, error) {
	n, ok := v.(json.Number)
	if !ok {
		return 0, fmt.Errorf("expected integer number")
	}
	s := n.String()
	if strings.ContainsAny(s, ".eE") {
		return 0, fmt.Errorf("%q is not an integer", s)
	}
	x, err := strconv.ParseInt(s, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("%q is not a valid integer: %w", s, err)
	}
	return x, nil
}

// Row is one decision rule: conjunction of Conditions plus an Action.
type Row struct {
	ID         string               `json:"id,omitempty"`
	Action     string               `json:"action"`
	Conditions map[string]Condition `json:"conditions"`
}

// Table is the bundled field-domain + rule payload.
type Table struct {
	Fields []Field `json:"fields"`
	Rows   []Row   `json:"rows"`
}

// Issue is a structured validation error.
type Issue struct {
	Where   string `json:"where"` // "table" | "field" | "row" | "partial"
	Field   string `json:"field,omitempty"`
	Row     string `json:"row,omitempty"`
	Message string `json:"message"`
}

// Validate checks all hard limits and invariants. Every returned issue makes
// the table unpublishable; the editor keeps its draft regardless.
func Validate(t *Table) []Issue {
	var issues []Issue
	add := func(where, field, row, msg string) {
		issues = append(issues, Issue{Where: where, Field: field, Row: row, Message: msg})
	}

	if len(t.Fields) == 0 {
		add("table", "", "", "至少需要一个字段")
	}
	if len(t.Fields) > MaxFields {
		add("table", "", "", fmt.Sprintf("字段数最多 %d，当前 %d", MaxFields, len(t.Fields)))
	}
	if len(t.Rows) == 0 {
		add("table", "", "", "至少需要一条规则")
	}
	if len(t.Rows) > MaxRows {
		add("table", "", "", fmt.Sprintf("规则数最多 %d，当前 %d", MaxRows, len(t.Rows)))
	}

	seenIDs := map[string]bool{}
	fieldByID := map[string]Field{}
	for i, f := range t.Fields {
		if strings.TrimSpace(f.ID) == "" {
			add("field", f.ID, "", fmt.Sprintf("第 %d 个字段缺少 id", i+1))
			continue
		}
		if !isASCII(f.ID) {
			add("field", f.ID, "", "字段 ID 必须是 ASCII 字符串（排序按字节序）")
		}
		if seenIDs[f.ID] {
			add("field", f.ID, "", "字段 ID 重复")
		}
		seenIDs[f.ID] = true
		fieldByID[f.ID] = f

		switch f.Kind {
		case KindInteger:
			if f.Min == nil || f.Max == nil {
				add("field", f.ID, "", "整数字段必须提供 min 和 max")
				continue
			}
			lo, hi := *f.Min, *f.Max
			if lo < 0 || hi > MaxIntegerBound {
				add("field", f.ID, "", fmt.Sprintf("整数域必须落在闭区间 0..%d 内", MaxIntegerBound))
			}
			if lo > hi {
				add("field", f.ID, "", fmt.Sprintf("整数域下界 %d 大于上界 %d", lo, hi))
			}
		case KindEnum:
			if len(f.Values) == 0 {
				add("field", f.ID, "", "枚举域至少需要一个值")
			}
			if len(f.Values) > MaxEnumValues {
				add("field", f.ID, "", fmt.Sprintf("枚举域最多 %d 个值，当前 %d", MaxEnumValues, len(f.Values)))
			}
			seenVals := map[string]bool{}
			for _, v := range f.Values {
				if v == "" {
					add("field", f.ID, "", "枚举值不能为空字符串（未知字段必须用“未指定”，不能用空串）")
				}
				if !isASCII(v) {
					add("field", f.ID, "", fmt.Sprintf("枚举值 %q 必须是非空 ASCII", v))
				}
				if seenVals[v] {
					add("field", f.ID, "", fmt.Sprintf("枚举值 %q 重复", v))
				}
				seenVals[v] = true
			}
		default:
			add("field", f.ID, "", fmt.Sprintf("未知字段类型 %q（只支持 integer / enum）", f.Kind))
		}
	}

	for ri, r := range t.Rows {
		rowLabel := r.ID
		if rowLabel == "" {
			rowLabel = fmt.Sprintf("row#%d", ri+1)
		}
		if strings.TrimSpace(r.Action) == "" {
			add("row", "", rowLabel, "规则动作 action 不能为空")
		}
		if len(r.Conditions) == 0 {
			// Empty conditions mean "matches everything" — valid catch-all row.
			continue
		}
		for fid, cond := range r.Conditions {
			f, ok := fieldByID[fid]
			if !ok {
				add("row", fid, rowLabel, fmt.Sprintf("条件引用了未定义字段 %q", fid))
				continue
			}
			switch f.Kind {
			case KindInteger:
				if cond.Interval == nil {
					add("row", fid, rowLabel, "整数字段条件必须是 [lo, hi] 闭区间")
					continue
				}
				lo, hi := cond.Interval[0], cond.Interval[1]
				if lo > hi {
					add("row", fid, rowLabel, fmt.Sprintf("非法区间 [%d, %d]：下界大于上界（草稿已保留，未覆盖已发布表）", lo, hi))
				}
				if f.Min != nil && f.Max != nil && (lo < *f.Min || hi > *f.Max) {
					add("row", fid, rowLabel, fmt.Sprintf("区间 [%d, %d] 超出字段域 [%d, %d]", lo, hi, *f.Min, *f.Max))
				}
			case KindEnum:
				if cond.Enum == nil {
					add("row", fid, rowLabel, "枚举字段条件必须是值数组")
					continue
				}
				if len(cond.Enum) == 0 {
					add("row", fid, rowLabel, "枚举条件集合为空；省略该字段条件才表示全域")
				}
				domain := map[string]bool{}
				for _, v := range f.Values {
					domain[v] = true
				}
				seen := map[string]bool{}
				for _, v := range cond.Enum {
					if !domain[v] {
						add("row", fid, rowLabel, fmt.Sprintf("枚举条件值 %q 不在字段域 %v 中", v, f.Values))
					}
					if seen[v] {
						add("row", fid, rowLabel, fmt.Sprintf("枚举条件值 %q 重复", v))
					}
					seen[v] = true
				}
			}
		}
	}
	return issues
}

func isASCII(s string) bool {
	for i := 0; i < len(s); i++ {
		if s[i] > 127 {
			return false
		}
	}
	return true
}

// normalize returns a defensive copy with fields sorted by ID (ASCII byte
// order), enum domain values sorted, and missing row IDs assigned. Row order
// is preserved because row indexes are the stable identity in witnesses.
func normalize(t *Table) *Table {
	out := &Table{Rows: make([]Row, len(t.Rows))}
	out.Fields = make([]Field, len(t.Fields))
	copy(out.Fields, t.Fields)
	sort.SliceStable(out.Fields, func(i, j int) bool { return out.Fields[i].ID < out.Fields[j].ID })
	for i := range out.Fields {
		f := &out.Fields[i]
		if f.Kind == KindEnum {
			f.Values = append([]string(nil), f.Values...)
			sort.Strings(f.Values)
		}
		if f.Min != nil {
			v := *f.Min
			f.Min = &v
		}
		if f.Max != nil {
			v := *f.Max
			f.Max = &v
		}
	}
	for i, r := range t.Rows {
		nr := Row{ID: r.ID, Action: r.Action, Conditions: map[string]Condition{}}
		if nr.ID == "" {
			nr.ID = fmt.Sprintf("row-%d", i+1)
		}
		for fid, c := range r.Conditions {
			nc := Condition{}
			if c.Interval != nil {
				iv := *c.Interval
				nc.Interval = &iv
			}
			if c.Enum != nil {
				nc.Enum = append([]string(nil), c.Enum...)
				sort.Strings(nc.Enum)
			}
			nr.Conditions[fid] = nc
		}
		out.Rows[i] = nr
	}
	return out
}

// ReviewRequest is the HTTP / CLI envelope. A nil Partial means the full
// -domain review; a non-nil (even empty) map additionally runs partial analysis.
type ReviewRequest struct {
	Table   Table                      `json:"table"`
	Partial map[string]json.RawMessage `json:"partial"`
}

// ParsePartial validates a partial input against the normalized fields.
// Omitted keys are unknown; null is treated as omitted. Unknown / out-of-domain
// / type-mismatched values are returned as Issues (input errors).
func ParsePartial(raw map[string]json.RawMessage, fields []Field) (map[string]any, []Issue) {
	parsed := map[string]any{}
	var issues []Issue
	byID := map[string]Field{}
	for _, f := range fields {
		byID[f.ID] = f
	}
	for fid, rb := range raw {
		f, ok := byID[fid]
		if !ok {
			issues = append(issues, Issue{Where: "partial", Field: fid, Message: fmt.Sprintf("部分输入包含未知字段 %q", fid)})
			continue
		}
		trimmed := bytes.TrimSpace(rb)
		if len(trimmed) == 0 || string(trimmed) == "null" {
			continue // explicitly unknown
		}
		dec := json.NewDecoder(bytes.NewReader(trimmed))
		dec.UseNumber()
		var v any
		if err := dec.Decode(&v); err != nil {
			issues = append(issues, Issue{Where: "partial", Field: fid, Message: "值不是合法 JSON"})
			continue
		}
		switch f.Kind {
		case KindInteger:
			n, ok := v.(json.Number)
			if !ok {
				issues = append(issues, Issue{Where: "partial", Field: fid, Message: "整数字段需要整数，不能是空串或其他类型"})
				continue
			}
			x, err := integerFromNumber(n)
			if err != nil {
				issues = append(issues, Issue{Where: "partial", Field: fid, Message: err.Error()})
				continue
			}
			if x < *f.Min || x > *f.Max {
				issues = append(issues, Issue{Where: "partial", Field: fid, Message: fmt.Sprintf("值 %d 越出域 [%d, %d]", x, *f.Min, *f.Max)})
				continue
			}
			parsed[fid] = x
		case KindEnum:
			s, ok := v.(string)
			if !ok {
				issues = append(issues, Issue{Where: "partial", Field: fid, Message: "枚举字段需要字符串值"})
				continue
			}
			if !containsString(f.Values, s) {
				issues = append(issues, Issue{Where: "partial", Field: fid, Message: fmt.Sprintf("值 %q 不在枚举域 %v 中", s, f.Values)})
				continue
			}
			parsed[fid] = s
		}
	}
	return parsed, issues
}

func containsString(xs []string, s string) bool {
	for _, x := range xs {
		if x == s {
			return true
		}
	}
	return false
}
