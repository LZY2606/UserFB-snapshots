package engine_test

import (
	"os"
	"testing"

	"ruleserver/internal/engine"
	"ruleserver/internal/spec"
)

func mustBuild(t *testing.T, raw *engine.RawSpec) *engine.Spec {
	t.Helper()
	s, err := engine.Build(raw)
	if err != nil {
		t.Fatalf("build: %v", err)
	}
	return s
}

func intField(id string, min, max int) engine.Field {
	return engine.Field{ID: id, Kind: "integer", Min: min, Max: max}
}

func row(id string, action string, conds engine.Conditions) engine.Row {
	return engine.Row{ID: id, Action: action, Conditions: conds}
}

// The packaged table must report the gap at draft/601+ and the conflict
// region final/500..600, each with the lexicographically smallest witness.
func TestPackagedTable(t *testing.T) {
	data, err := os.ReadFile("../../materials/table.json")
	if err != nil {
		t.Fatal(err)
	}
	raw, err := spec.Parse(data)
	if err != nil {
		t.Fatal(err)
	}
	s := mustBuild(t, raw)
	res := s.Analyze()
	if !res.Exhaustive || res.Regions != res.Cells || res.Regions == 0 {
		t.Fatalf("analysis not exhaustive: %+v", res)
	}
	if len(res.Gaps) != 1 {
		t.Fatalf("want 1 gap region, got %d: %+v", len(res.Gaps), res.Gaps)
	}
	gap := res.Gaps[0].Witness.Config
	if gap["quality"] != "draft" || gap["width"].(int) != 601 {
		t.Fatalf("unexpected gap witness: %+v", gap)
	}
	if len(res.Conflicts) != 1 {
		t.Fatalf("want 1 conflict region, got %d", len(res.Conflicts))
	}
	conf := res.Conflicts[0]
	if conf.Witness.Config["quality"] != "final" || conf.Witness.Config["width"].(int) != 500 {
		t.Fatalf("unexpected conflict witness: %+v", conf.Witness.Config)
	}
	if len(conf.Actions) != 2 || conf.Actions[0] != "compact" || conf.Actions[1] != "full" {
		t.Fatalf("unexpected conflict actions: %v", conf.Actions)
	}
	// The witness drill-down must name both rules.
	ids, err := s.Matches(conf.Witness.Config)
	if err != nil {
		t.Fatal(err)
	}
	if len(ids) != 2 {
		t.Fatalf("witness matches %v, want r1 and r2", ids)
	}
}

// Adjacent closed intervals [0,4] and [5,9] cover the domain with no gap:
// the boundary 4/5 must not open a phantom hole.
func TestNormalAdjacentBoundaries(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{0, 4}}),
			row("r2", "HIGH", engine.Conditions{"x": []any{5, 9}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Gaps) != 0 || len(res.Conflicts) != 0 {
		t.Fatalf("expected full coverage, got gaps=%d conflicts=%d", len(res.Gaps), len(res.Conflicts))
	}
}

// Overlapping intervals with different actions conflict; the smallest
// witness is the lower endpoint of the overlap.
func TestConflictMinWitness(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{0, 6}}),
			row("r2", "HIGH", engine.Conditions{"x": []any{5, 9}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Conflicts) != 1 {
		t.Fatalf("want 1 conflict region, got %d", len(res.Conflicts))
	}
	if res.Conflicts[0].Witness.Config["x"].(int) != 5 {
		t.Fatalf("min conflict witness must be x=5, got %v", res.Conflicts[0].Witness.Config)
	}
	if len(res.Gaps) != 0 {
		t.Fatalf("unexpected gaps: %+v", res.Gaps)
	}
}

func TestGapMinWitness(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{0, 3}}),
			row("r2", "HIGH", engine.Conditions{"x": []any{5, 9}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Gaps) != 1 || res.Gaps[0].Witness.Config["x"].(int) != 4 {
		t.Fatalf("want single gap at x=4, got %+v", res.Gaps)
	}
}

// Duplicate rules with the SAME action overlap harmlessly; identical
// different-action duplicates are conflicts.
func TestDuplicateSameActionAllowed(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{0, 9}}),
			row("r2", "LOW", engine.Conditions{"x": []any{0, 9}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Gaps) != 0 || len(res.Conflicts) != 0 {
		t.Fatalf("same-action duplicates must be allowed, got %+v %+v", res.Gaps, res.Conflicts)
	}
}

// A rule with no conditions matches the whole domain; a single such row
// covers everything.
func TestEmptyConditionRowCoversAll(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 1_000_000)},
		Rows:   []engine.Row{row("r1", "ANY", engine.Conditions{})},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Gaps) != 0 || len(res.Conflicts) != 0 {
		t.Fatalf("empty-condition row should cover the full domain")
	}
	if res.Cells != 1 {
		t.Fatalf("one row endpoint set means one segment, cells=%d", res.Cells)
	}
}

// The million-scale domain is analyzed via partition segments (a handful
// of regions), never by enumerating 1,000,001 values.
func TestLargeDomainDoesNotExpand(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{
			intField("a", 0, 1_000_000),
			intField("b", 0, 1_000_000),
		},
		Rows: []engine.Row{
			row("r1", "X", engine.Conditions{"a": []any{0, 500_000}}),
			row("r2", "Y", engine.Conditions{"a": []any{500_001, 1_000_000}, "b": []any{0, 100}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if res.Cells > 64 {
		t.Fatalf("partition exploded to %d cells; must stay endpoint-bounded", res.Cells)
	}
	if len(res.Gaps) == 0 {
		t.Fatalf("table should leave gaps (b>100 under r2 region etc.)")
	}
}

func TestInvalidIntervalRejected(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{6, 2}}),
		},
	}
	if _, err := engine.Build(raw); err == nil {
		t.Fatal("lo > hi must be rejected")
	}
}

func TestPartialInput(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{intField("x", 0, 9)},
		Rows: []engine.Row{
			row("r1", "LOW", engine.Conditions{"x": []any{0, 3}}),
			row("r2", "HIGH", engine.Conditions{"x": []any{5, 9}}),
		},
	}
	s := mustBuild(t, raw)
	// Empty partial: both actions reachable and a gap possible.
	res, err := s.AnalyzePartial(engine.PartialInput{})
	if err != nil {
		t.Fatal(err)
	}
	if len(res.PossibleActions) != 2 || !res.GapPossible {
		t.Fatalf("empty partial: %+v", res)
	}
	if res.GapWitness == nil || res.GapWitness.Config["x"].(int) != 4 {
		t.Fatalf("gap witness wrong: %+v", res.GapWitness)
	}
	// Restricting to the LOW interval removes the gap possibility.
	r := [2]int{0, 3}
	res2, err := s.AnalyzePartial(engine.PartialInput{"x": {IntegerRange: &r}})
	if err != nil {
		t.Fatal(err)
	}
	if res2.GapPossible || len(res2.PossibleActions) != 1 || res2.PossibleActions[0] != "LOW" {
		t.Fatalf("restricted partial: %+v", res2)
	}
	// Out-of-domain and wrong-type inputs are errors, not defaults.
	if _, err := s.AnalyzePartial(engine.PartialInput{"x": {EnumValues: []string{"z"}}}); err == nil {
		t.Fatal("type error must be reported")
	}
	bad := [2]int{-1, 3}
	if _, err := s.AnalyzePartial(engine.PartialInput{"x": {IntegerRange: &bad}}); err == nil {
		t.Fatal("out-of-domain input must be reported")
	}
}

// Enum ordering for the lexicographic minimum uses ASCII order.
func TestEnumOrdering(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{
			{ID: "mode", Kind: "enum", Values: []string{"z", "a", "m"}},
			intField("n", 0, 2),
		},
		Rows: []engine.Row{
			row("r1", "P", engine.Conditions{"mode": []any{"z"}}),
		},
	}
	res := mustBuild(t, raw).Analyze()
	if len(res.Gaps) == 0 {
		t.Fatal("expected gaps")
	}
	if res.Gaps[0].Witness.Config["mode"] != "a" || res.Gaps[0].Witness.Config["n"].(int) != 0 {
		t.Fatalf("lexicographic minimum must be mode=a,n=0, got %+v", res.Gaps[0].Witness.Config)
	}
}
