// Package enumerate is an independent, deliberately simple brute-force
// checker used ONLY on small domains. It re-derives gaps and conflicts by
// iterating every complete configuration, so it can cross-check the
// segment-partition engine without sharing any code path with it.
package enumerate

import (
	"fmt"
	"sort"

	"ruleserver/internal/engine"
)

// MaxCartesian bounds the brute-force work; the million-scale production
// domain must be analyzed by the engine, never by this package.
const MaxCartesian = 200000

// Result is the brute-force truth for a small table.
type Result struct {
	Checked    int                 `json:"checked"`
	Gaps       []engine.Finding    `json:"gaps"`
	Conflicts  []engine.Finding    `json:"conflicts"`
	AllActions []string            `json:"allActions"`
	ConfigRows map[string][]string `json:"configRows,omitempty"`
}

// Check enumerates the full Cartesian product of the (small) domains and
// classifies every complete configuration directly against the raw rows.
func Check(raw *engine.RawSpec) (*Result, error) {
	spec, err := engine.Build(raw)
	if err != nil {
		return nil, err
	}
	domains := make([][]any, len(spec.Fields))
	total := 1
	for fi, f := range spec.Fields {
		if f.Kind == "integer" {
			for v := f.Min; v <= f.Max; v++ {
				domains[fi] = append(domains[fi], v)
			}
		} else {
			vals := append([]string(nil), f.Values...)
			sort.Strings(vals)
			for _, v := range vals {
				domains[fi] = append(domains[fi], v)
			}
		}
		total *= len(domains[fi])
		if total > MaxCartesian {
			return nil, fmt.Errorf("cartesian product %d exceeds brute-force limit %d; use the partition engine", total, MaxCartesian)
		}
	}

	res := &Result{ConfigRows: map[string][]string{}}
	actionSet := map[string]bool{}
	cfg := make(engine.Config, len(spec.Fields))
	seenGap, seenConflict := map[string]bool{}, map[string]bool{}

	var walk func(int)
	walk = func(fi int) {
		if fi == len(spec.Fields) {
			res.Checked++
			var hitRows []string
			acts := map[string]bool{}
			for _, row := range spec.Rows {
				if rowAccepts(spec, row, cfg) {
					hitRows = append(hitRows, row.ID)
					acts[row.Action] = true
					actionSet[row.Action] = true
				}
			}
			key := configKey(spec, cfg)
			res.ConfigRows[key] = hitRows
			if len(hitRows) == 0 {
				if !seenGap[key] {
					seenGap[key] = true
					res.Gaps = append(res.Gaps, engine.Finding{Kind: "gap", Witness: engine.Witness{Config: cloneCfg(cfg), RowIDs: []string{}, Actions: []string{}}})
				}
				return
			}
			if len(acts) > 1 {
				if !seenConflict[key] {
					seenConflict[key] = true
					var as []string
					for a := range acts {
						as = append(as, a)
					}
					sort.Strings(as)
					res.Conflicts = append(res.Conflicts, engine.Finding{
						Kind:    "conflict",
						Witness: engine.Witness{Config: cloneCfg(cfg), RowIDs: append([]string(nil), hitRows...)},
						Actions: as,
					})
				}
			}
			return
		}
		f := spec.Fields[fi]
		for _, v := range domains[fi] {
			cfg[f.ID] = v
			walk(fi + 1)
		}
	}
	walk(0)

	// Findings are emitted in lexicographic traversal order (integer by
	// numeric value, enum by ASCII), i.e. smallest witness first.
	for a := range actionSet {
		res.AllActions = append(res.AllActions, a)
	}
	sort.Strings(res.AllActions)
	return res, nil
}

// rowAccepts evaluates one row against one complete configuration using
// plain per-field comparisons, independent of the segment machinery.
func rowAccepts(spec *engine.Spec, row engine.Row, cfg engine.Config) bool {
	for _, f := range spec.Fields {
		cond, ok := row.Conditions[f.ID]
		if !ok {
			continue
		}
		if f.Kind == "integer" {
			arr := cond.([]any)
			lo, _ := engine.AsInt(arr[0])
			hi, _ := engine.AsInt(arr[1])
			v := cfg[f.ID].(int)
			if v < lo || v > hi {
				return false
			}
		} else {
			v := cfg[f.ID].(string)
			hit := false
			for _, x := range cond.([]any) {
				if x.(string) == v {
					hit = true
					break
				}
			}
			if !hit {
				return false
			}
		}
	}
	return true
}

func configKey(spec *engine.Spec, cfg engine.Config) string {
	key := ""
	for fi, f := range spec.Fields {
		if fi > 0 {
			key += "|"
		}
		key += fmt.Sprint(cfg[f.ID])
	}
	return key
}

func cloneCfg(c engine.Config) engine.Config {
	out := engine.Config{}
	for k, v := range c {
		out[k] = v
	}
	return out
}
