package httpapi_test

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"testing"

	"ruleserver/internal/engine"
	"ruleserver/internal/httpapi"
)

func newServer(t *testing.T) http.Handler {
	t.Helper()
	data, err := os.ReadFile("../../materials/table.json")
	if err != nil {
		t.Fatal(err)
	}
	var raw engine.RawSpec
	if err := json.Unmarshal(data, &raw); err != nil {
		t.Fatal(err)
	}
	return httpapi.NewHandler(&raw, "../../web")
}

func post(t *testing.T, h http.Handler, path string, body any) (int, map[string]any) {
	t.Helper()
	b, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, path, bytes.NewReader(b))
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	var out map[string]any
	if rec.Body.Len() > 0 {
		if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
			t.Fatalf("decode %s: %v body=%s", path, err, rec.Body.String())
		}
	}
	return rec.Code, out
}

func get(t *testing.T, h http.Handler, path string) (int, []byte) {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, path, nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec.Code, rec.Body.Bytes()
}

func TestPublishedSpecAndStatic(t *testing.T) {
	h := newServer(t)
	code, body := get(t, h, "/api/spec")
	if code != http.StatusOK {
		t.Fatalf("GET /api/spec status %d", code)
	}
	var raw engine.RawSpec
	if err := json.Unmarshal(body, &raw); err != nil {
		t.Fatal(err)
	}
	if len(raw.Fields) != 2 || len(raw.Rows) != 2 {
		t.Fatalf("unexpected published spec: %+v", raw)
	}
	for _, p := range []string{"/", "/app.js", "/app.css", "/examples.json"} {
		code, b := get(t, h, p)
		if code != http.StatusOK || len(b) == 0 {
			t.Fatalf("static asset %s: status %d len %d", p, code, len(b))
		}
	}
}

func TestAnalyzeEndpoint(t *testing.T) {
	h := newServer(t)
	raw := engine.RawSpec{
		Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
		Rows: []engine.Row{
			{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 6}}},
			{ID: "r2", Action: "HIGH", Conditions: engine.Conditions{"x": []any{5, 9}}},
		},
	}
	code, out := post(t, h, "/api/analyze", raw)
	if code != http.StatusOK {
		t.Fatalf("status %d: %v", code, out)
	}
	if out["exhaustive"] != true {
		t.Fatal("analysis must be marked exhaustive")
	}
	conflicts, _ := out["conflicts"].([]any)
	if len(conflicts) != 1 {
		t.Fatalf("want 1 conflict, got %v", out["conflicts"])
	}
}

func TestPartialAndMatchEndpoints(t *testing.T) {
	h := newServer(t)
	raw := engine.RawSpec{
		Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
		Rows: []engine.Row{
			{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 3}}},
			{ID: "r2", Action: "HIGH", Conditions: engine.Conditions{"x": []any{5, 9}}},
		},
	}
	// Empty partial -> both actions and a gap possible.
	code, out := post(t, h, "/api/partial", map[string]any{"spec": raw, "partial": map[string]any{}})
	if code != http.StatusOK {
		t.Fatalf("partial status %d: %v", code, out)
	}
	if out["gapPossible"] != true {
		t.Fatalf("gap should be possible: %v", out)
	}
	acts, _ := out["possibleActions"].([]any)
	if len(acts) != 2 {
		t.Fatalf("want 2 possible actions, got %v", acts)
	}
	// Witness drill-down on the gap config returns no rows.
	code, out = post(t, h, "/api/match", map[string]any{"spec": raw, "config": map[string]any{"x": 4}})
	if code != http.StatusOK {
		t.Fatalf("match status %d: %v", code, out)
	}
	rows, _ := out["rowIds"].([]any)
	if len(rows) != 0 {
		t.Fatalf("x=4 must match nothing, got %v", rows)
	}
	// A covered config matches exactly its rule.
	_, out = post(t, h, "/api/match", map[string]any{"spec": raw, "config": map[string]any{"x": 7}})
	rows, _ = out["rowIds"].([]any)
	if len(rows) != 1 || rows[0] != "r2" {
		t.Fatalf("x=7 must match r2, got %v", rows)
	}
	// Out-of-domain is a 400 input error, not a silent default.
	code, _ = post(t, h, "/api/match", map[string]any{"spec": raw, "config": map[string]any{"x": 999}})
	if code != http.StatusBadRequest {
		t.Fatalf("out-of-domain must be 400, got %d", code)
	}
}

func TestValidateRejectsInvalidDraft(t *testing.T) {
	h := newServer(t)
	bad := engine.RawSpec{
		Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
		Rows: []engine.Row{
			{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{8, 2}}},
		},
	}
	code, out := post(t, h, "/api/validate", bad)
	if code != http.StatusOK || out["valid"] != false {
		t.Fatalf("invalid draft must report valid=false, got %d %v", code, out)
	}
	good := engine.RawSpec{
		Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
		Rows:   []engine.Row{{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 9}}}},
	}
	code, out = post(t, h, "/api/validate", good)
	if code != http.StatusOK || out["valid"] != true {
		t.Fatalf("valid draft rejected: %d %v", code, out)
	}
}

func TestEnumerateCrossCheck(t *testing.T) {
	h := newServer(t)
	small := engine.RawSpec{
		Fields: []engine.Field{
			{ID: "m", Kind: "enum", Values: []string{"a", "b"}},
			{ID: "n", Kind: "integer", Min: 0, Max: 2},
		},
		Rows: []engine.Row{
			{ID: "r1", Action: "P", Conditions: engine.Conditions{"m": []any{"a"}, "n": []any{0, 1}}},
			{ID: "r2", Action: "Q", Conditions: engine.Conditions{"m": []any{"a"}, "n": []any{1, 2}}},
		},
	}
	code, out := post(t, h, "/api/enumerate", small)
	if code != http.StatusOK {
		t.Fatalf("enumerate status %d: %v", code, out)
	}
	if int(out["checked"].(float64)) != 6 {
		t.Fatalf("6 configs expected, got %v", out["checked"])
	}
}
