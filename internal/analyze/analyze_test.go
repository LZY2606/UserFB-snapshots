package analyze

import (
	"encoding/json"
	"math/big"
	"testing"
)

func intPtr(x int64) *int64 { return &x }

func caseTable() Table {
	// Mirrors materials/cases.json three scenarios are built per test.
	return Table{Fields: []Field{{ID: "x", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)}}}
}

func rowX(id, action string, lo, hi int64) Row {
	return Row{ID: id, Action: action, Conditions: map[string]Condition{
		"x": {Interval: &[2]int64{lo, hi}},
	}}
}

func TestNormalAdjacentBoundaryNoFakeGap(t *testing.T) {
	tbl := caseTable()
	tbl.Rows = []Row{rowX("low", "LOW", 0, 4), rowX("high", "HIGH", 5, 9)}
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("unexpected validation issues: %+v", issues)
	}
	if rep.Summary.GapRegions != 0 || rep.MinGap != nil {
		t.Fatalf("normal table must have no gap, got regions=%d minGap=%+v", rep.Summary.GapRegions, rep.MinGap)
	}
	if rep.Summary.ConflictRegions != 0 || rep.MinConflict != nil {
		t.Fatalf("normal table must have no conflict, got regions=%d", rep.Summary.ConflictRegions)
	}
	if rep.Summary.AtomicRegions != 2 {
		t.Fatalf("adjacent intervals must yield exactly 2 atomic segments, got %d (%v)", rep.Summary.AtomicRegions, rep.Summary.CellSegments)
	}
	if rep.Summary.TotalConfigs != "10" {
		t.Fatalf("single x domain [0,9] total configs must be 10, got %s", rep.Summary.TotalConfigs)
	}
	if !rep.CrossCheck.Eligible || !rep.CrossCheck.Consistent {
		t.Fatalf("crosscheck must run and agree: %+v", rep.CrossCheck)
	}
	if rep.CrossCheck.Enumerated != 10 {
		t.Fatalf("expected 10 enumerated configs, got %d", rep.CrossCheck.Enumerated)
	}
}

func TestCounterexampleMinConflictAtFive(t *testing.T) {
	tbl := caseTable()
	tbl.Rows = []Row{rowX("low", "LOW", 0, 6), rowX("high", "HIGH", 5, 9)}
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep.MinConflict == nil {
		t.Fatal("expected a min conflict witness")
	}
	if len(rep.MinConflict.Values) != 1 || rep.MinConflict.Values[0] != int64(5) {
		t.Fatalf("min conflict must be x=5, got %v", rep.MinConflict.Values)
	}
	if got := rep.MinConflict.Actions; len(got) != 2 || got[0] != "HIGH" || got[1] != "LOW" {
		t.Fatalf("actions must be ASCII-sorted [HIGH LOW], got %v", got)
	}
	if got := rep.MinConflict.RowIndexes; len(got) != 2 || got[0] != 0 || got[1] != 1 {
		t.Fatalf("witness must hit rows 0 and 1, got %v", got)
	}
	if len(rep.MinConflict.Rows) != 2 || rep.MinConflict.Rows[0].Action != "LOW" || rep.MinConflict.Rows[1].Action != "HIGH" {
		t.Fatalf("witness rows must preserve row order LOW then HIGH: %+v", rep.MinConflict.Rows)
	}
	if rep.Summary.ConflictRegions != 1 {
		t.Fatalf("only the [5,6] overlap is one conflict region, got %d", rep.Summary.ConflictRegions)
	}
	if rep.Summary.GapRegions != 0 {
		t.Fatalf("overlapping cover must have no gap, got %d", rep.Summary.GapRegions)
	}
	if !rep.CrossCheck.Consistent {
		t.Fatalf("crosscheck disagrees: %v", rep.CrossCheck.Checks)
	}
}

func TestRecoveryMinGapFourAndPartialUnion(t *testing.T) {
	tbl := caseTable()
	tbl.Rows = []Row{rowX("low", "LOW", 0, 3), rowX("high", "HIGH", 5, 9)}

	// Full review: minimal gap x=4.
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep.MinGap == nil || rep.MinGap.Values[0] != int64(4) {
		t.Fatalf("min gap must be x=4, got %+v", rep.MinGap)
	}
	if rep.MinGap.Rows != nil && len(rep.MinGap.Rows) != 0 {
		t.Fatalf("gap witness must hit zero rows")
	}
	if rep.Summary.GapConfigs != "1" {
		t.Fatalf("gap is exactly the single config x=4, got %s", rep.Summary.GapConfigs)
	}

	// Partial {} = every field unknown.
	rep2, issues := Review(tbl, map[string]json.RawMessage{})
	if len(issues) != 0 {
		t.Fatalf("partial issues: %+v", issues)
	}
	pr := rep2.Partial
	if pr == nil {
		t.Fatal("partial report missing")
	}
	if !pr.GapPossible || pr.GapWitness == nil || pr.GapWitness.Values[0] != int64(4) {
		t.Fatalf("partial must find gap possible at x=4: %+v", pr)
	}
	if pr.ConflictPossible {
		t.Fatal("disjoint rows must not allow conflict")
	}
	if got := pr.PossibleActions; len(got) != 2 || got[0] != "HIGH" || got[1] != "LOW" {
		t.Fatalf("possible actions must be ASCII union [HIGH LOW], got %v", got)
	}
	if pr.CrossCheck == nil || !pr.CrossCheck.Consistent {
		t.Fatalf("partial crosscheck must agree: %+v", pr.CrossCheck)
	}
}

func TestPartialKnownValueDoesNotDefaultUnknownField(t *testing.T) {
	// Two integer fields. Partial fixes x=0 only; y is unknown and must NOT
	// be treated as 0 (which would exclude the y∈[5,9] row).
	tbl := Table{Fields: []Field{
		{ID: "x", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)},
		{ID: "y", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)},
	}}
	tbl.Rows = []Row{
		{ID: "row-yhi", Action: "YHI", Conditions: map[string]Condition{
			"x": {Interval: &[2]int64{0, 9}},
			"y": {Interval: &[2]int64{5, 9}},
		}},
		{ID: "row-ylo", Action: "YLO", Conditions: map[string]Condition{
			"x": {Interval: &[2]int64{0, 9}},
			"y": {Interval: &[2]int64{0, 4}},
		}},
	}
	partial := map[string]json.RawMessage{"x": json.RawMessage("0")}
	rep, issues := Review(tbl, partial)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	pr := rep.Partial
	if len(pr.UnknownFields) != 1 || pr.UnknownFields[0] != "y" {
		t.Fatalf("y must remain unknown, got %v", pr.UnknownFields)
	}
	if len(pr.PossibleActions) != 2 {
		t.Fatalf("unknown y must keep both rows possible (not default y=0), got %v", pr.PossibleActions)
	}
	// y ranges partition [0,9], so no gap and no conflict under x=0.
	if pr.GapPossible || pr.ConflictPossible {
		t.Fatalf("partitioning y ranges must be complete and consistent: gap=%v conflict=%v", pr.GapPossible, pr.ConflictPossible)
	}
	if pr.CrossCheck == nil || !pr.CrossCheck.Consistent {
		t.Fatalf("partial crosscheck mismatch: %+v", pr.CrossCheck)
	}
}

func TestPartialInvalidTypesAndOutOfDomain(t *testing.T) {
	tbl := caseTable()
	tbl.Rows = []Row{rowX("r", "A", 0, 9)}
	for _, raw := range []string{`"abc"`, `5.5`, `10`, `-1`, `""`} {
		_, issues := Review(tbl, map[string]json.RawMessage{"x": json.RawMessage(raw)})
		if len(issues) == 0 {
			t.Fatalf("partial x=%s must be an input error", raw)
		}
	}
	if _, issues := Review(tbl, map[string]json.RawMessage{"nope": json.RawMessage("1")}); len(issues) == 0 {
		t.Fatal("unknown partial field must error")
	}
}

func TestLexMinWitnessRespectsASCIIDFieldOrder(t *testing.T) {
	// Fields supplied out of ASCII order: "width" then "quality".
	// Sorted order is quality ('q') before width ('w'). The conflict needs
	// quality=final for r2; the lex-min conflict must therefore be
	// [quality=final, width=500] even though width appears first in JSON.
	tbl := Table{
		Fields: []Field{
			{ID: "width", Kind: KindInteger, Min: intPtr(0), Max: intPtr(1000)},
			{ID: "quality", Kind: KindEnum, Values: []string{"draft", "final"}},
		},
		Rows: []Row{
			{ID: "r1", Action: "compact", Conditions: map[string]Condition{
				"width": {Interval: &[2]int64{0, 600}},
			}},
			{ID: "r2", Action: "full", Conditions: map[string]Condition{
				"width":   {Interval: &[2]int64{500, 1000}},
				"quality": {Enum: []string{"final"}},
			}},
		},
	}
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep.MinConflict == nil {
		t.Fatal("expected conflict in bundled-style table")
	}
	want := []any{"final", int64(500)}
	if len(rep.MinConflict.Values) != 2 {
		t.Fatalf("values length: %v", rep.MinConflict.Values)
	}
	if rep.MinConflict.Values[0] != want[0] || rep.MinConflict.Values[1] != want[1] {
		t.Fatalf("lex-min conflict must be [final 500] in sorted field order, got %v", rep.MinConflict.Values)
	}
	if rep.MinConflict.Config["quality"] != "final" || rep.MinConflict.Config["width"] != int64(500) {
		t.Fatalf("config map wrong: %+v", rep.MinConflict.Config)
	}
	if !rep.CrossCheck.Consistent {
		t.Fatalf("crosscheck mismatch: %v", rep.CrossCheck.Checks)
	}
}

func TestDuplicateSameActionOverlapAllowed(t *testing.T) {
	tbl := caseTable()
	tbl.Rows = []Row{
		rowX("dup-a", "EXPORT", 0, 5),
		rowX("dup-b", "EXPORT", 4, 9),
		rowX("dup-c", "EXPORT", 0, 5), // exact duplicate of dup-a
	}
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep.Summary.ConflictRegions != 0 || rep.MinConflict != nil {
		t.Fatal("same-action overlaps and duplicates must not be conflicts")
	}
	if rep.Summary.GapRegions != 0 {
		t.Fatalf("union [0,9] covers domain, gaps=%d", rep.Summary.GapRegions)
	}
	if rep.Summary.SameActionRegions == 0 {
		t.Fatal("expected same-action overlap regions to be recorded")
	}
	// The overlap [4,5] and duplicate [0,5] cells hit 2-3 rows.
	if rep.CrossCheck == nil || !rep.CrossCheck.Consistent {
		t.Fatalf("crosscheck mismatch: %+v", rep.CrossCheck)
	}
}

func TestWorstCaseFourIntegerFieldsStaysRegionBased(t *testing.T) {
	tbl := Table{Fields: []Field{
		{ID: "a", Kind: KindInteger, Min: intPtr(0), Max: intPtr(1_000_000)},
		{ID: "b", Kind: KindInteger, Min: intPtr(0), Max: intPtr(1_000_000)},
		{ID: "c", Kind: KindInteger, Min: intPtr(0), Max: intPtr(1_000_000)},
		{ID: "d", Kind: KindInteger, Min: intPtr(0), Max: intPtr(1_000_000)},
	}}
	// 12 rows with scattered narrow intervals create up to 25 segments/field.
	rows := make([]Row, 12)
	for i := 0; i < 12; i++ {
		lo := int64(i * 80_000)
		hi := lo + 10_000
		rows[i] = Row{ID: "r", Action: "A", Conditions: map[string]Condition{
			"a": {Interval: &[2]int64{lo, hi}},
			"b": {Interval: &[2]int64{lo, hi}},
			"c": {Interval: &[2]int64{lo, hi}},
			"d": {Interval: &[2]int64{lo, hi}},
		}}
	}
	tbl.Rows = rows
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep.Summary.AtomicRegions > 25*25*25*25 {
		t.Fatalf("region count %d exceeds compressed bound", rep.Summary.AtomicRegions)
	}
	if rep.CrossCheck.Eligible {
		t.Fatal("million-scale Cartesian product must skip brute enumeration")
	}
	if rep.CrossCheck.Reason == "" {
		t.Fatal("skip reason must be reported")
	}
	// Config class counts must sum to the full domain Cartesian product
	// (1,000,001^4), kept as an exact big integer string.
	total, ok := new(big.Int).SetString(rep.Summary.TotalConfigs, 10)
	if !ok {
		t.Fatalf("total configs not a big integer: %q", rep.Summary.TotalConfigs)
	}
	wantTotal := new(big.Int).Exp(big.NewInt(1_000_001), big.NewInt(4), nil)
	if total.Cmp(wantTotal) != 0 {
		t.Fatalf("total configs = %s, want %s", total, wantTotal)
	}
	sum := new(big.Int)
	for _, s := range []string{rep.Summary.GapConfigs, rep.Summary.ConflictConfigs, rep.Summary.SameActionConfigs, rep.Summary.SingleRowConfigs} {
		v, ok := new(big.Int).SetString(s, 10)
		if !ok {
			t.Fatalf("class count %q not big int", s)
		}
		sum.Add(sum, v)
	}
	if sum.Cmp(total) != 0 {
		t.Fatalf("class config counts sum %s != total %s", sum, total)
	}
}

func TestValidationRejectsIllegalDrafts(t *testing.T) {
	bad := Table{
		Fields: []Field{{ID: "x", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)}},
		Rows: []Row{{ID: "r", Action: "A", Conditions: map[string]Condition{
			"x": {Interval: &[2]int64{9, 2}}, // lo > hi
		}}},
	}
	if issues := Validate(&bad); len(issues) == 0 {
		t.Fatal("lo>hi interval must be invalid")
	}
	outOfDomain := Table{
		Fields: []Field{{ID: "x", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)}},
		Rows: []Row{{ID: "r", Action: "A", Conditions: map[string]Condition{
			"x": {Interval: &[2]int64{10, 20}},
		}}},
	}
	if issues := Validate(&outOfDomain); len(issues) == 0 {
		t.Fatal("out-of-domain interval must be invalid")
	}
	unknownField := Table{
		Fields: []Field{{ID: "x", Kind: KindEnum, Values: []string{"a", "b"}}},
		Rows: []Row{{ID: "r", Action: "A", Conditions: map[string]Condition{
			"nope": {Enum: []string{"a"}},
		}}},
	}
	if issues := Validate(&unknownField); len(issues) == 0 {
		t.Fatal("condition on undefined field must be invalid")
	}
	tooManyRows := Table{Fields: []Field{{ID: "x", Kind: KindInteger, Min: intPtr(0), Max: intPtr(9)}}}
	for i := 0; i < 13; i++ {
		tooManyRows.Rows = append(tooManyRows.Rows, rowX("r", "A", 0, 9))
	}
	if issues := Validate(&tooManyRows); len(issues) == 0 {
		t.Fatal("13 rows must be rejected")
	}
}

func TestBareArrayJSONForms(t *testing.T) {
	payload := `{"fields":[{"id":"w","kind":"integer","min":0,"max":10},{"id":"q","kind":"enum","values":["a","b"]}],
	"rows":[{"id":"r","action":"X","conditions":{"w":[1,4],"q":["a"]}}]}`
	var tbl Table
	if err := json.Unmarshal([]byte(payload), &tbl); err != nil {
		t.Fatalf("bare array unmarshal: %v", err)
	}
	rep, issues := Review(tbl, nil)
	if len(issues) != 0 {
		t.Fatalf("issues: %+v", issues)
	}
	if rep == nil || rep.Summary.Rows != 1 {
		t.Fatal("review failed on shorthand JSON")
	}
}
