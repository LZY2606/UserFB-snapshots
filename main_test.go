package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"rule-review/internal/analyze"
)

func TestCLIAnalyzeThreeScenarios(t *testing.T) {
	payload := `{
      "table": {
        "fields": [{"id":"x","kind":"integer","min":0,"max":9}],
        "rows": [
          {"id":"a","action":"LOW","conditions":{"x":[0,4]}},
          {"id":"b","action":"HIGH","conditions":{"x":[5,9]}}
        ]
      }
    }`
	var stdout, stderr bytes.Buffer
	code := runCLI(strings.NewReader(payload), &stdout, &stderr)
	if code != 0 {
		t.Fatalf("runCLI exit=%d stderr=%s", code, stderr.String())
	}
	var rep map[string]any
	if err := json.Unmarshal(stdout.Bytes(), &rep); err != nil {
		t.Fatalf("stdout not JSON: %v\n%s", err, stdout.String())
	}
	summary := rep["summary"].(map[string]any)
	if summary["gapRegions"].(float64) != 0 || summary["conflictRegions"].(float64) != 0 {
		t.Fatalf("normal scenario should be clean: %+v", summary)
	}
}

func TestCLIValidationFailure(t *testing.T) {
	payload := `{"table":{"fields":[{"id":"x","kind":"integer","min":0,"max":9}],
	  "rows":[{"id":"r","action":"A","conditions":{"x":[9,2]}}]}}`
	var stdout, stderr bytes.Buffer
	code := runCLI(strings.NewReader(payload), &stdout, &stderr)
	if code != 1 {
		t.Fatalf("invalid table must exit 1, got %d", code)
	}
	var errBody map[string]any
	if err := json.Unmarshal(stdout.Bytes(), &errBody); err != nil {
		t.Fatalf("error JSON expected: %s", stdout.String())
	}
	if errBody["error"] != "invalid_table_or_partial" {
		t.Fatalf("unexpected error code: %v", errBody["error"])
	}
}

func TestHTTPReviewHandler(t *testing.T) {
	mux := NewMux()

	// Bundled table endpoint serves the embedded materials JSON.
	req := httptest.NewRequest(http.MethodGet, "/api/table", nil)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET /api/table status=%d", rec.Code)
	}
	var table map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &table); err != nil {
		t.Fatalf("table JSON: %v", err)
	}
	if _, ok := table["fields"]; !ok {
		t.Fatal("embedded table missing fields")
	}

	// Health.
	req = httptest.NewRequest(http.MethodGet, "/api/health", nil)
	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("health: %d %s", rec.Code, rec.Body.String())
	}

	// Review counterexample over HTTP.
	body := `{"table":{"fields":[{"id":"x","kind":"integer","min":0,"max":9}],
	  "rows":[{"id":"a","action":"LOW","conditions":{"x":[0,6]}},
	          {"id":"b","action":"HIGH","conditions":{"x":[5,9]}}]}}`
	req = httptest.NewRequest(http.MethodPost, "/api/review", strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("POST /api/review status=%d body=%s", rec.Code, rec.Body.String())
	}
	var rep struct {
		MinConflict *struct {
			Values []any `json:"values"`
		} `json:"minConflict"`
		CrossCheck struct {
			Consistent bool `json:"consistent"`
		} `json:"crossCheck"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &rep); err != nil {
		t.Fatalf("review JSON: %v", err)
	}
	if rep.MinConflict == nil || len(rep.MinConflict.Values) != 1 || rep.MinConflict.Values[0] != float64(5) {
		t.Fatalf("HTTP min conflict must be x=5: %+v", rep.MinConflict)
	}
	if !rep.CrossCheck.Consistent {
		t.Fatal("HTTP crosscheck should agree")
	}

	// Invalid table -> 400 structured error.
	bad := `{"table":{"fields":[{"id":"x","kind":"enum","values":["a"]}],
	  "rows":[{"id":"r","action":"A","conditions":{"x":["z"]}}]}}`
	req = httptest.NewRequest(http.MethodPost, "/api/review", strings.NewReader(bad))
	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid review should be 400, got %d", rec.Code)
	}
	var errResp map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &errResp)
	if errResp["error"] != "table_invalid" {
		t.Fatalf("expected table_invalid, got %v", errResp["error"])
	}

	// Static index, scripts and every bundled example are embedded and served.
	for _, path := range []string{
		"/", "/app.js", "/styles.css", "/enumcheck.js",
		"/examples/boundary.json", "/examples/conflict-boundary.json",
		"/examples/duplicate-same.json", "/examples/partial-gap.json",
	} {
		req = httptest.NewRequest(http.MethodGet, path, nil)
		rec = httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s status=%d body=%.200s", path, rec.Code, rec.Body.String())
		}
	}
}

// TestBundledJSONAnalyses runs the real analyzer over the embedded shipped
// payloads: materials/table.json and every web/examples/*.json.
func TestBundledJSONAnalyses(t *testing.T) {
	var shipped analyze.Table
	if err := json.Unmarshal(defaultTableJSON, &shipped); err != nil {
		t.Fatalf("materials/table.json must parse via the Condition unmarshaler: %v", err)
	}
	rep, issues := analyze.Review(shipped, nil)
	if len(issues) != 0 {
		t.Fatalf("shipped table invalid: %+v", issues)
	}
	if rep.MinConflict == nil || len(rep.MinConflict.Values) != 2 ||
		rep.MinConflict.Values[0] != "final" || rep.MinConflict.Values[1] != int64(500) {
		t.Fatalf("shipped table min conflict must be [final 500], got %+v", rep.MinConflict)
	}
	if rep.MinGap == nil || rep.MinGap.Values[0] != "draft" || rep.MinGap.Values[1] != int64(601) {
		t.Fatalf("shipped table min gap must be [draft 601], got %+v", rep.MinGap)
	}
	if !rep.CrossCheck.Consistent {
		t.Fatalf("shipped table crosscheck inconsistent: %v", rep.CrossCheck.Checks)
	}

	exampleExpectations := map[string]func(*testing.T, *analyze.Report){
		"boundary.json": func(t *testing.T, r *analyze.Report) {
			if r.Summary.GapRegions != 0 || r.Summary.ConflictRegions != 0 {
				t.Fatalf("boundary example must be clean: gap=%d conflict=%d", r.Summary.GapRegions, r.Summary.ConflictRegions)
			}
		},
		"conflict-boundary.json": func(t *testing.T, r *analyze.Report) {
			if r.MinConflict == nil || r.MinConflict.Values[0] != int64(5) {
				t.Fatalf("conflict example min witness must be x=5: %+v", r.MinConflict)
			}
		},
		"duplicate-same.json": func(t *testing.T, r *analyze.Report) {
			if r.Summary.ConflictRegions != 0 || r.Summary.GapRegions != 0 {
				t.Fatalf("duplicate same-action example must be clean")
			}
			if r.Summary.SameActionRegions == 0 {
				t.Fatal("duplicate same-action overlap regions must be recorded")
			}
		},
		"partial-gap.json": func(t *testing.T, r *analyze.Report) {
			if r.Partial == nil || !r.Partial.GapPossible || r.Partial.GapWitness == nil ||
				r.Partial.GapWitness.Values[0] != int64(4) {
				t.Fatalf("partial example must find gap x=4: %+v", r.Partial)
			}
			if got := r.Partial.PossibleActions; len(got) != 2 || got[0] != "HIGH" || got[1] != "LOW" {
				t.Fatalf("partial example actions must be [HIGH LOW], got %v", got)
			}
		},
	}

	for name, check := range exampleExpectations {
		raw, err := webFS.ReadFile("web/examples/" + name)
		if err != nil {
			t.Fatalf("embedded example %s: %v", name, err)
		}
		var ex struct {
			Table   analyze.Table              `json:"table"`
			Partial map[string]json.RawMessage `json:"partial"`
		}
		if err := json.Unmarshal(raw, &ex); err != nil {
			t.Fatalf("example %s parse: %v", name, err)
		}
		r, iss := analyze.Review(ex.Table, ex.Partial)
		if len(iss) != 0 {
			t.Fatalf("example %s invalid: %+v", name, iss)
		}
		check(t, r)
		if !r.CrossCheck.Consistent {
			t.Fatalf("example %s full crosscheck mismatch", name)
		}
		if r.Partial != nil && r.Partial.CrossCheck != nil && r.Partial.CrossCheck.Eligible && !r.Partial.CrossCheck.Consistent {
			t.Fatalf("example %s partial crosscheck mismatch", name)
		}
	}
}
