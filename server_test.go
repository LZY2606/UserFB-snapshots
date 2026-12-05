package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"lrlab/engine"
)

func serveJSON(t *testing.T, h http.Handler, method, target string, body any) *httptest.ResponseRecorder {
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
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestStaticPageAndAssets(t *testing.T) {
	mux := newMux(newService())
	for _, p := range []string{"/", "/app.js", "/styles.css"} {
		req := httptest.NewRequest("GET", p, nil)
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s status=%d", p, rec.Code)
		}
	}
	home := httptest.NewRecorder()
	mux.ServeHTTP(home, httptest.NewRequest("GET", "/", nil))
	if !strings.Contains(home.Body.String(), "/app.js") {
		t.Fatal("index.html should reference /app.js")
	}
	appjs := httptest.NewRecorder()
	mux.ServeHTTP(appjs, httptest.NewRequest("GET", "/app.js", nil))
	if !strings.Contains(appjs.Body.String(), "cellKey") {
		t.Fatal("app.js should contain identity-key logic")
	}
}

func TestExamplesEndpoint(t *testing.T) {
	mux := newMux(newService())
	rec := serveJSON(t, mux, "GET", "/api/examples", nil)
	if rec.Code != 200 {
		t.Fatalf("examples status=%d body=%s", rec.Code, rec.Body.String())
	}
	var resp struct {
		OK       bool      `json:"ok"`
		Examples []Example `json:"examples"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.OK || len(resp.Examples) < 3 {
		t.Fatalf("examples not loaded: ok=%v n=%d", resp.OK, len(resp.Examples))
	}
	if resp.Examples[0].ID != "merge-trap" {
		t.Fatalf("first example should be merge-trap, got %s", resp.Examples[0].ID)
	}
}

func TestHTTPAnalyzeAndChoiceReplay(t *testing.T) {
	mux := newMux(newService())

	// Exact materials/grammar.json through the HTTP envelope.
	body := map[string]any{
		"grammar": json.RawMessage(materialGrammarJSON),
		"tokens":  []string{"a", "c", "d"},
	}
	rec := serveJSON(t, mux, "POST", "/api/analyze", body)
	if rec.Code != 200 {
		t.Fatalf("analyze status=%d body=%s", rec.Code, rec.Body.String())
	}
	var resp struct {
		OK       bool             `json:"ok"`
		Analysis *engine.Analysis `json:"analysis"`
		Error    string           `json:"error"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.OK || resp.Analysis == nil {
		t.Fatalf("analyze envelope bad: %+v err=%s", resp.OK, resp.Error)
	}
	an := resp.Analysis
	if len(an.LR1.SRConflicts)+len(an.LR1.RRConflicts) != 0 {
		t.Fatal("materials trap grammar must be LR(1) conflict-free over HTTP")
	}
	if len(an.MergeOnly) != 2 {
		t.Fatalf("mergeOnly=%d want 2", len(an.MergeOnly))
	}

	// Start an LALR parse and drive to the conflict cell.
	start := serveJSON(t, mux, "POST", "/api/parse/start", body)
	if start.Code != 200 {
		t.Fatalf("parse start status=%d body=%s", start.Code, start.Body.String())
	}
	var startResp struct {
		OK      bool               `json:"ok"`
		Session engine.SessionView `json:"session"`
	}
	if err := json.Unmarshal(start.Body.Bytes(), &startResp); err != nil {
		t.Fatal(err)
	}
	sess := startResp.Session
	if sess.Status != "running" {
		t.Fatalf("initial session status=%s", sess.Status)
	}

	var conflict *engine.ConflictInfo
	for i := 0; i < 100; i++ {
		step := serveJSON(t, mux, "POST", "/api/parse/step", map[string]any{
			"sessionId": sess.SessionID, "choiceKey": "",
		})
		var sr struct {
			OK      bool               `json:"ok"`
			Session engine.SessionView `json:"session"`
			Error   string             `json:"error"`
		}
		if err := json.Unmarshal(step.Body.Bytes(), &sr); err != nil {
			t.Fatal(err)
		}
		if !sr.OK {
			t.Fatalf("step failed: %s", sr.Error)
		}
		sess = sr.Session
		if sess.Status == "await_choice" {
			conflict = sess.Conflict
			break
		}
		if sess.Status == "accepted" || sess.Status == "error" {
			t.Fatalf("expected conflict pause, reached %s: %+v", sess.Status, sess.LastStep)
		}
	}
	if conflict == nil || conflict.Terminal != "d" || len(conflict.Candidates) != 2 {
		t.Fatalf("conflict payload wrong: %+v", conflict)
	}

	// Apply the context-correct choice reduce|a1 and drive to acceptance.
	choice := "reduce|a1"
	for i := 0; i < 100; i++ {
		step := serveJSON(t, mux, "POST", "/api/parse/step", map[string]any{
			"sessionId": sess.SessionID, "choiceKey": choice,
		})
		var sr struct {
			OK      bool               `json:"ok"`
			Session engine.SessionView `json:"session"`
		}
		if err := json.Unmarshal(step.Body.Bytes(), &sr); err != nil {
			t.Fatal(err)
		}
		sess = sr.Session
		choice = "" // subsequent steps are ordinary single actions
		if sess.Status == "accepted" || sess.Status == "error" {
			break
		}
	}
	if sess.Status != "accepted" {
		t.Fatalf("after choosing a1 parse should accept, status=%s last=%+v", sess.Status, sess.LastStep)
	}
}

func TestHTTPBadGrammarReturns400(t *testing.T) {
	mux := newMux(newService())
	rec := serveJSON(t, mux, "POST", "/api/analyze", map[string]any{
		"rules": []string{},
	})
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 for empty rule set, got %d body=%s", rec.Code, rec.Body.String())
	}
	// 未声明且不在 lhs 中的符号也应被拒绝（显式声明模式）。
	rec2 := serveJSON(t, mux, "POST", "/api/analyze", map[string]any{
		"terminals":    []string{"a"},
		"nonterminals": []string{"S"},
		"start":        "S",
		"rules":        []map[string]any{{"id": "x", "lhs": "S", "rhs": []string{"b"}}},
	})
	if rec2.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 for undeclared symbol, got %d body=%s", rec2.Code, rec2.Body.String())
	}
}
