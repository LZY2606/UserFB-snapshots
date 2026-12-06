package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"

	"borrowgraph/internal/checker"
)

func do(t *testing.T, handler http.HandlerFunc, payload interface{}) (int, map[string]interface{}) {
	t.Helper()
	b, err := json.Marshal(payload)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, "/", bytes.NewReader(b))
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	handler(rec, req)
	var out map[string]interface{}
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	return rec.Code, out
}

func TestCheckHandlerNormal(t *testing.T) {
	code, out := do(t, handleCheck, map[string]interface{}{
		"program": []interface{}{"own A", "shared A as r", "read r", "end r"},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d: %v", code, out)
	}
	if out["legal"] != true {
		t.Fatalf("expected legal, got %v", out)
	}
	diags, ok := out["diagnostics"].([]interface{})
	if !ok || len(diags) != 0 {
		t.Fatalf("diagnostics must be a non-null empty list, got %v", out["diagnostics"])
	}
}

func TestCheckHandlerViolationAndWitness(t *testing.T) {
	code, out := do(t, handleCheck, map[string]interface{}{
		"program": []interface{}{"own A", "mut A as p", "mut p as c", "write p", "end c"},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d", code)
	}
	if out["legal"] != false {
		t.Fatalf("expected illegal")
	}
	diags := out["diagnostics"].([]interface{})
	d := diags[0].(map[string]interface{})
	if d["verified"] != true {
		t.Fatalf("independent replay must verify the witness: %v", d)
	}
	if d["line"].(float64) != 3 {
		t.Fatalf("expected violation at line 3, got %v", d["line"])
	}
}

func TestStaleWitnessRejected(t *testing.T) {
	prog := map[string]interface{}{
		"flags":   []interface{}{"b"},
		"program": []interface{}{"own A", "own B", map[string]interface{}{"if": "b", "then": []interface{}{"mut A as r"}, "else": []interface{}{"mut B as r"}}},
	}
	code, res := do(t, handleCheck, prog)
	if code != http.StatusOK || res["legal"] != true {
		t.Fatalf("expected legal, got %d %v", code, res)
	}
	oldHash := res["programHash"].(string)

	edited := map[string]interface{}{
		"flags":   []interface{}{"b"},
		"program": []interface{}{"own A", "read A"},
	}
	payload := map[string]interface{}{
		"flags":       []interface{}{"b"},
		"program":     []interface{}{"own A", "read A"},
		"values":      map[string]bool{"b": false},
		"programHash": oldHash,
	}
	code, out := do(t, handleTrace, payload)
	if code != http.StatusConflict {
		t.Fatalf("stale witness must be rejected with 409, got %d %v", code, out)
	}
	if out["stale"] != "true" && out["stale"] != true {
		t.Fatalf("stale flag missing: %v", out)
	}
	_ = edited
}

func TestTraceHandlerIncludesFrozenStates(t *testing.T) {
	code, out := do(t, handleTrace, map[string]interface{}{
		"program": []interface{}{"own A", "mut A as p", "mut p as c"},
		"values":  map[string]interface{}{},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d: %v", code, out)
	}
	steps := out["steps"].([]interface{})
	last := steps[len(steps)-1].(map[string]interface{})
	bindings := last["state"].(map[string]interface{})["bindings"].([]interface{})
	found := false
	for _, raw := range bindings {
		b := raw.(map[string]interface{})
		if b["name"] == "p" {
			found = true
			if b["frozen"] != true {
				t.Fatalf("p must be frozen while c is alive: %v", b)
			}
		}
	}
	if !found {
		t.Fatalf("binding p not in snapshot: %v", bindings)
	}
}

func TestReplayHandlerIndependent(t *testing.T) {
	code, out := do(t, handleReplay, map[string]interface{}{
		"program": []interface{}{"own A", "mut A as p", "mut p as c", "write p"},
		"values":  map[string]interface{}{},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d: %v", code, out)
	}
	viols := out["violations"].([]interface{})
	if len(viols) != 1 {
		t.Fatalf("expected one replayed violation, got %v", out)
	}
	v := viols[0].(map[string]interface{})
	if v["code"] != checker.CodeFrozen {
		t.Fatalf("expected %s, got %v", checker.CodeFrozen, v["code"])
	}
}

func TestParseErrorsAre400(t *testing.T) {
	code, out := do(t, handleCheck, map[string]interface{}{
		"flags":   []interface{}{"b"},
		"program": []interface{}{"bogus A"},
	})
	if code != http.StatusBadRequest {
		t.Fatalf("bad instruction must be 400, got %d %v", code, out)
	}
	if out["error"] == nil {
		t.Fatalf("expected error message, got %v", out)
	}
}

func TestDemoProgramFromMaterials(t *testing.T) {
	// The shipped sample must analyse: it has a genuine freeze violation in
	// both branches of flag b.
	code, out := do(t, handleCheck, map[string]interface{}{
		"flags": []interface{}{"b"},
		"program": []interface{}{
			"own A",
			"own B",
			map[string]interface{}{
				"if":   "b",
				"then": []interface{}{"mut A as r"},
				"else": []interface{}{"mut B as r"},
			},
			"shared r as s",
			"write r",
			"end s",
		},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d: %v", code, out)
	}
	if out["legal"] != false {
		t.Fatalf("sample must be illegal, got %v", out["legal"])
	}
	diags := out["diagnostics"].([]interface{})
	if len(diags) != 1 {
		t.Fatalf("expected one diagnostic position, got %v", diags)
	}
	d := diags[0].(map[string]interface{})
	if d["code"] != checker.CodeFrozen {
		t.Fatalf("expected FROZEN, got %v", d["code"])
	}
	if d["verified"] != true {
		t.Fatalf("witness must replay, got %v", d)
	}
}
