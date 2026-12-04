package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"borrowcheck/internal/lang"
)

func doRequest(t *testing.T, h http.Handler, method, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var rdr *bytes.Reader
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		rdr = bytes.NewReader(b)
	} else {
		rdr = bytes.NewReader(nil)
	}
	req := httptest.NewRequest(method, target, rdr)
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestHealthHandler(t *testing.T) {
	s := New()
	rec := doRequest(t, s.Handler(), http.MethodGet, "/api/health", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d body=%s", rec.Code, rec.Body.String())
	}
	var h map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &h); err != nil {
		t.Fatal(err)
	}
	if h["ok"] != true || h["service"] != "borrowcheck" {
		t.Fatalf("health body = %s", rec.Body.String())
	}
}

func TestAnalyzeHandlerCounterexample(t *testing.T) {
	s := New()
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "mut A as p"},
		{Text: "mut p as c"},
		{Text: "write p"},
		{Text: "end c"},
		{Text: "write p"},
	}}
	rec := doRequest(t, s.Handler(), http.MethodPost, "/api/analyze", map[string]any{"doc": doc})
	if rec.Code != http.StatusOK {
		t.Fatalf("status=%d body=%s", rec.Code, rec.Body.String())
	}
	var res map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &res); err != nil {
		t.Fatal(err)
	}
	diags, _ := res["diagnostics"].([]any)
	if len(diags) != 1 {
		t.Fatalf("expected 1 diagnostic over HTTP, got %d: %s", len(diags), rec.Body.String())
	}
	d := diags[0].(map[string]any)
	loc := d["loc"].(map[string]any)
	if loc["path"] != "program[3]" || d["code"] != "FROZEN_BY_CHILD" {
		t.Fatalf("unexpected diagnostic: %+v", d)
	}
}

func TestReplayStaleHandler(t *testing.T) {
	s := New()
	doc := lang.Doc{Program: []lang.Node{{Text: "own A"}, {Text: "shared A as r"}}}
	rec := doRequest(t, s.Handler(), http.MethodPost, "/api/replay", map[string]any{
		"doc": doc,
		"witness": map[string]any{
			"assignment":    map[string]bool{},
			"programHash":   "0000000000000000000000000000000000000000000000000000000000000000",
			"locPath":       "program[1]",
			"code":          "NAME_NOT_BOUND",
		},
	})
	if rec.Code != http.StatusConflict {
		t.Fatalf("expected 409 stale, got %d body=%s", rec.Code, rec.Body.String())
	}
	var body map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &body); err != nil {
		t.Fatal(err)
	}
	errBody := body["error"].(map[string]any)
	if errBody["code"] != "STALE_WITNESS" {
		t.Fatalf("error body = %s", rec.Body.String())
	}
}

func TestTraceAndReplayHandlers(t *testing.T) {
	s := New()
	doc := lang.Doc{Program: []lang.Node{
		{Text: "own A"},
		{Text: "mut A as p"},
		{Text: "mut p as c"},
		{Text: "write p"},
		{Text: "end c"},
		{Text: "write p"},
	}}

	// /api/trace returns ordered steps with freeze/resume transitions.
	rec := doRequest(t, s.Handler(), http.MethodPost, "/api/trace", map[string]any{
		"doc":        doc,
		"assignment": map[string]bool{},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("trace status=%d body=%s", rec.Code, rec.Body.String())
	}
	var trace struct {
		Steps []map[string]any `json:"steps"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &trace); err != nil {
		t.Fatal(err)
	}
	if len(trace.Steps) != 6 {
		t.Fatalf("trace steps = %d, want 6", len(trace.Steps))
	}
	frozen := false
	resumed := false
	for _, st := range trace.Steps {
		trans, _ := st["transitions"].([]any)
		for _, tr := range trans {
			m := tr.(map[string]any)
			if m["name"] == "p" && m["to"] == "frozen" {
				frozen = true
			}
			if m["name"] == "p" && m["from"] == "frozen" && m["to"] == "mut" {
				resumed = true
			}
		}
	}
	if !frozen || !resumed {
		t.Fatalf("trace must show p freeze and resume (frozen=%v resumed=%v)", frozen, resumed)
	}

	// /api/replay with the matching witness verifies the target.
	analyzeRec := doRequest(t, s.Handler(), http.MethodPost, "/api/analyze", map[string]any{"doc": doc})
	var analysis map[string]any
	if err := json.Unmarshal(analyzeRec.Body.Bytes(), &analysis); err != nil {
		t.Fatal(err)
	}
	diag := analysis["diagnostics"].([]any)[0].(map[string]any)
	witness := diag["witness"].(map[string]any)
	loc := diag["loc"].(map[string]any)
	rec = doRequest(t, s.Handler(), http.MethodPost, "/api/replay", map[string]any{
		"doc":     doc,
		"witness": witness,
		"locPath": loc["path"],
		"code":    diag["code"],
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("replay status=%d body=%s", rec.Code, rec.Body.String())
	}
	var replay map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &replay); err != nil {
		t.Fatal(err)
	}
	if replay["verified"] != true {
		t.Fatalf("replay should verify witness: %s", rec.Body.String())
	}
}

func TestStaticEditorAssetsEmbedded(t *testing.T) {
	s := New()
	rec := doRequest(t, s.Handler(), http.MethodGet, "/", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / status=%d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "借用图实验室") {
		t.Fatal("index.html should be served from embedded assets")
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/html") {
		t.Fatalf("index content-type = %q", ct)
	}

	for _, asset := range []string{"/app.mjs", "/replay.mjs", "/canonical.mjs", "/editor-core.mjs", "/styles.css"} {
		rec = doRequest(t, s.Handler(), http.MethodGet, asset, nil)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s status=%d body=%s", asset, rec.Code, rec.Body.String()[:min(200, rec.Body.Len())])
		}
	}
	rec = doRequest(t, s.Handler(), http.MethodGet, "/replay.mjs", nil)
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "javascript") {
		t.Fatalf("replay.mjs content-type = %q", ct)
	}
	if !strings.Contains(rec.Body.String(), "replayDocument") {
		t.Fatal("replay.mjs asset content unexpected")
	}
}

func min(a, b int) int {
	if a < b {
		return a
	}
	return b
}
