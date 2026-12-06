package analyze

import (
	"fmt"
	"math/big"
	"reflect"
	"sort"
	"strings"
)

// bruteFullCheck independently enumerates EVERY concrete complete config in
// the small domain Cartesian product and evaluates rows with scalar checks.
// It shares no code path with the compressed-region engine above.
func bruteFullCheck(t *Table, rep *Report) *CrossCheck {
	cc := &CrossCheck{Method: "independent-brute-force-cartesian-enumeration", Checks: []string{}}
	sizes := make([]int64, len(t.Fields))
	total := big.NewInt(1)
	for i, f := range t.Fields {
		if f.Kind == KindInteger {
			sizes[i] = *f.Max - *f.Min + 1
		} else {
			sizes[i] = int64(len(f.Values))
		}
		total.Mul(total, big.NewInt(sizes[i]))
	}
	if !total.IsInt64() || total.Int64() > BruteLimit {
		cc.Eligible = false
		cc.Reason = fmt.Sprintf("完整域配置数 %s 超过小域枚举阈值 %d；区域分析已穷尽规则划分的原子区域，枚举核对跳过", total.String(), BruteLimit)
		cc.DomainConfigs = -1
		return cc
	}
	n := total.Int64()
	cc.Eligible = true
	cc.DomainConfigs = n
	cc.Enumerated = n

	var minGap, minConflict []any
	var gapCount, conflictCount int64
	allActions := map[string]bool{}

	valuesPerField := make([][]any, len(t.Fields))
	for i, f := range t.Fields {
		if f.Kind == KindInteger {
			for v := *f.Min; v <= *f.Max; v++ {
				valuesPerField[i] = append(valuesPerField[i], v)
			}
		} else {
			for _, v := range f.Values { // normalized: ASCII sorted
				valuesPerField[i] = append(valuesPerField[i], v)
			}
		}
	}
	cfg := make([]any, len(t.Fields))
	var dfs func(fi int)
	dfs = func(fi int) {
		if fi == len(t.Fields) {
			matched := matchRowsAt(t, cfg)
			actions := distinctActions(t, matched)
			for _, a := range actions {
				allActions[a] = true
			}
			switch {
			case len(matched) == 0:
				gapCount++
				if minGap == nil {
					minGap = append([]any(nil), cfg...)
				}
			case len(actions) >= 2:
				conflictCount++
				if minConflict == nil {
					minConflict = append([]any(nil), cfg...)
				}
			}
			return
		}
		for _, v := range valuesPerField[fi] {
			cfg[fi] = v
			dfs(fi + 1)
		}
	}
	dfs(0)

	var regionMinGap, regionMinConflict []any
	if rep.MinGap != nil {
		regionMinGap = rep.MinGap.Values
	}
	if rep.MinConflict != nil {
		regionMinConflict = rep.MinConflict.Values
	}
	gapCountRegion, _ := new(big.Int).SetString(rep.Summary.GapConfigs, 10)
	conflictCountRegion, _ := new(big.Int).SetString(rep.Summary.ConflictConfigs, 10)

	cc.Consistent = reflect.DeepEqual(minGap, regionMinGap) &&
		reflect.DeepEqual(minConflict, regionMinConflict) &&
		gapCountRegion != nil && gapCountRegion.Int64() == gapCount &&
		conflictCountRegion != nil && conflictCountRegion.Int64() == conflictCount

	cc.Checks = append(cc.Checks, fmt.Sprintf("暴力枚举 %d 个完整配置（独立标量求值，未使用区间压缩）", n))
	cc.Checks = append(cc.Checks, compareLine("最小缺口见证", minGap, regionMinGap))
	cc.Checks = append(cc.Checks, compareLine("最小冲突见证", minConflict, regionMinConflict))
	cc.Checks = append(cc.Checks, fmt.Sprintf("缺口配置数：枚举 %d / 区域分析 %s", gapCount, rep.Summary.GapConfigs))
	cc.Checks = append(cc.Checks, fmt.Sprintf("冲突配置数：枚举 %d / 区域分析 %s", conflictCount, rep.Summary.ConflictConfigs))
	if cc.Consistent {
		cc.Checks = append(cc.Checks, "结论：枚举核对与区域分析完全一致")
	} else {
		cc.Checks = append(cc.Checks, "结论：不一致！请检查区域引擎")
	}
	return cc
}

// brutePartialCheck enumerates every complete extension of a partial input.
func brutePartialCheck(t *Table, parsed map[string]any, pr *PartialReport) *PartialCross {
	pc := &PartialCross{Checks: []string{}}
	valuesPerField := make([][]any, len(t.Fields))
	total := big.NewInt(1)
	for i, f := range t.Fields {
		if v, known := parsed[f.ID]; known {
			valuesPerField[i] = []any{v}
		} else if f.Kind == KindInteger {
			for x := *f.Min; x <= *f.Max; x++ {
				valuesPerField[i] = append(valuesPerField[i], x)
			}
		} else {
			for _, v := range f.Values {
				valuesPerField[i] = append(valuesPerField[i], v)
			}
		}
		total.Mul(total, big.NewInt(int64(len(valuesPerField[i]))))
	}
	if !total.IsInt64() || total.Int64() > BruteLimit {
		pc.Eligible = false
		pc.Reason = fmt.Sprintf("符合部分输入的完整配置数 %s 超过阈值 %d，部分结论由区域分析穷尽给出", total.String(), BruteLimit)
		return pc
	}
	n := total.Int64()
	pc.Eligible = true
	pc.ExtensionConfigs = n
	pc.Enumerated = n

	var minGap, minConflict []any
	var gapPossible, conflictPossible bool
	actionSet := map[string]bool{}
	cfg := make([]any, len(t.Fields))
	var dfs func(fi int)
	dfs = func(fi int) {
		if fi == len(t.Fields) {
			matched := matchRowsAt(t, cfg)
			actions := distinctActions(t, matched)
			for _, a := range actions {
				actionSet[a] = true
			}
			switch {
			case len(matched) == 0:
				gapPossible = true
				if minGap == nil {
					minGap = append([]any(nil), cfg...)
				}
			case len(actions) >= 2:
				conflictPossible = true
				if minConflict == nil {
					minConflict = append([]any(nil), cfg...)
				}
			}
			return
		}
		for _, v := range valuesPerField[fi] {
			cfg[fi] = v
			dfs(fi + 1)
		}
	}
	dfs(0)

	bruteActions := make([]string, 0, len(actionSet))
	for a := range actionSet {
		bruteActions = append(bruteActions, a)
	}
	sort.Strings(bruteActions)

	var regionGap, regionConflict []any
	if pr.GapWitness != nil {
		regionGap = pr.GapWitness.Values
	}
	if pr.ConflictWitness != nil {
		regionConflict = pr.ConflictWitness.Values
	}
	pc.Consistent = gapPossible == pr.GapPossible &&
		conflictPossible == pr.ConflictPossible &&
		reflect.DeepEqual(minGap, regionGap) &&
		reflect.DeepEqual(minConflict, regionConflict) &&
		reflect.DeepEqual(bruteActions, pr.PossibleActions)

	pc.Checks = append(pc.Checks, fmt.Sprintf("枚举符合 partial 的 %d 个完整扩展", n))
	pc.Checks = append(pc.Checks, fmt.Sprintf("可能动作：枚举 %s / 分析 %s", joinActions(bruteActions), joinActions(pr.PossibleActions)))
	pc.Checks = append(pc.Checks, compareLine("partial 最小缺口", minGap, regionGap))
	pc.Checks = append(pc.Checks, compareLine("partial 最小冲突", minConflict, regionConflict))
	if pc.Consistent {
		pc.Checks = append(pc.Checks, "结论：部分输入枚举核对一致")
	} else {
		pc.Checks = append(pc.Checks, "结论：部分输入枚举不一致！")
	}
	return pc
}

// matchRowsAt evaluates all rows at one concrete complete config using scalar
// conditions only — the independent evaluation path.
func matchRowsAt(t *Table, cfg []any) []int {
	var matched []int
	for ri, row := range t.Rows {
		ok := true
		for fi, f := range t.Fields {
			cond, constrained := row.Conditions[f.ID]
			if !constrained {
				continue
			}
			switch f.Kind {
			case KindInteger:
				if cond.Interval == nil {
					ok = false
					break
				}
				v, isInt := cfg[fi].(int64)
				if !isInt || v < cond.Interval[0] || v > cond.Interval[1] {
					ok = false
				}
			case KindEnum:
				v, isStr := cfg[fi].(string)
				if !isStr || !containsString(cond.Enum, v) {
					ok = false
				}
			}
			if !ok {
				break
			}
		}
		if ok {
			matched = append(matched, ri)
		}
	}
	return matched
}

func distinctActions(t *Table, matched []int) []string {
	set := map[string]bool{}
	for _, ri := range matched {
		set[t.Rows[ri].Action] = true
	}
	out := make([]string, 0, len(set))
	for a := range set {
		out = append(out, a)
	}
	sort.Strings(out)
	return out
}

func compareLine(label string, brute, region []any) string {
	if reflect.DeepEqual(brute, region) {
		return fmt.Sprintf("%s一致：%s", label, formatValues(brute))
	}
	return fmt.Sprintf("%s不一致：枚举 %s vs 区域 %s", label, formatValues(brute), formatValues(region))
}

func formatValues(vs []any) string {
	if vs == nil {
		return "∅(无)"
	}
	parts := make([]string, len(vs))
	for i, v := range vs {
		switch x := v.(type) {
		case string:
			parts[i] = fmt.Sprintf("%q", x)
		default:
			parts[i] = fmt.Sprintf("%v", x)
		}
	}
	return "[" + strings.Join(parts, ", ") + "]"
}

func joinActions(xs []string) string {
	if len(xs) == 0 {
		return "[]"
	}
	return "[" + strings.Join(xs, ", ") + "]"
}
