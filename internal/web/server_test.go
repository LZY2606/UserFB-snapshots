package web

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"

	"lralr/internal/grammar"
	"lralr/internal/parser"
)

var classicGrammar = grammar.Input{
	Terminals:    []string{"a", "b", "c", "d", "e"},
	Nonterminals: []string{"S", "A", "B"},
	Start:        "S",
	Rules: []grammar.Rule{
		{ID: "s1", LHS: "S", Rhs: []string{"a", "A", "d"}},
		{ID: "s2", LHS: "S", Rhs: []string{"b", "A", "e"}},
		{ID: "s3", LHS: "S", Rhs: []string{"a", "B", "e"}},
		{ID: "s4", LHS: "S", Rhs: []string{"b", "B", "d"}},
		{ID: "a1", LHS: "A", Rhs: []string{"c"}},
		{ID: "b1", LHS: "B", Rhs: []string{"c"}},
	},
}

func postJSON(t *testing.T, h http.Handler, path string, body any) (int, map[string]any) {
	t.Helper()
	raw, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, path, bytes.NewReader(raw))
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	out := map[string]any{}
	if rec.Body.Len() > 0 {
		if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
			t.Fatalf("response is not JSON: %s", rec.Body.String())
		}
	}
	return rec.Code, out
}

func TestAnalyzeEndpoint(t *testing.T) {
	h := NewMux()
	code, out := postJSON(t, h, "/api/analyze", classicGrammar)
	if code != http.StatusOK {
		t.Fatalf("status %d body %v", code, out)
	}
	canon, _ := out["canonical"].(map[string]any)
	lalr, _ := out["lalr"].(map[string]any)
	if len(canon["conflicts"].([]any)) != 0 {
		t.Error("canonical table should be conflict-free")
	}
	if len(lalr["conflicts"].([]any)) == 0 {
		t.Error("LALR table should contain merge conflicts")
	}
}

func TestParseEndpointConflictThenResolution(t *testing.T) {
	h := NewMux()
	code, out := postJSON(t, h, "/api/parse", ParseRequest{
		Grammar: classicGrammar, Tokens: []string{"a", "c", "d"}, Table: "lalr",
	})
	if code != http.StatusOK {
		t.Fatalf("status %d body %v", code, out)
	}
	trace := out["trace"].(map[string]any)
	if trace["status"] != "conflict" {
		t.Fatalf("unresolved LALR parse must stop at conflict, got %v", trace["status"])
	}
	conflict := trace["conflict"].(map[string]any)
	identity := conflict["stateIdentity"].(string)

	code, out = postJSON(t, h, "/api/parse", ParseRequest{
		Grammar: classicGrammar, Tokens: []string{"a", "c", "d"}, Table: "lalr",
		Resolutions: []parser.Resolution{{
			StateIdentity: identity, Lookahead: "d", Kind: "reduce", RuleID: "a1",
		}},
	})
	if code != http.StatusOK {
		t.Fatalf("status %d body %v", code, out)
	}
	trace = out["trace"].(map[string]any)
	if trace["status"] != "accepted" {
		t.Fatalf("identity-based resolution should accept, got %v", trace["status"])
	}
}

func TestInvalidGrammarReturnsBadRequest(t *testing.T) {
	h := NewMux()
	bad := classicGrammar
	bad.Terminals = []string{"a", "$"}
	code, out := postJSON(t, h, "/api/analyze", bad)
	if code != http.StatusBadRequest || out["error"] == nil {
		t.Fatalf("reserved EOF must yield 400 with error text, got %d %v", code, out)
	}
}

func TestStaticIndexServed(t *testing.T) {
	h := NewMux()
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("index page status %d", rec.Code)
	}
	if !bytes.Contains(rec.Body.Bytes(), []byte("LR(1) / LALR(1)")) {
		t.Fatal("served page is not the embedded index.html")
	}
	req = httptest.NewRequest(http.MethodGet, "/app.js", nil)
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !bytes.Contains(rec.Body.Bytes(), []byte("addEventListener")) {
		t.Fatalf("app.js must be served from embedded assets, status %d", rec.Code)
	}
}
