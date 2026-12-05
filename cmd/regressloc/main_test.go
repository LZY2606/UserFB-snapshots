package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// exerciseServer drives the real HTTP handlers the way the browser does.
func newTestServer(t *testing.T) (*server, *http.ServeMux) {
	t.Helper()
	srv := &server{dataDir: t.TempDir()}
	return srv, newMux(srv)
}

func post(t *testing.T, mux *http.ServeMux, path string, body any) (*httptest.ResponseRecorder, map[string]any) {
	t.Helper()
	data, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, path, bytes.NewReader(data))
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	var out map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	return rec, out
}

func analysisOf(t *testing.T, out map[string]any) map[string]any {
	t.Helper()
	a, ok := out["analysis"].(map[string]any)
	if !ok {
		t.Fatalf("missing analysis in %v", out)
	}
	return a
}

func TestHTTPFlow(t *testing.T) {
	_, mux := newTestServer(t)

	rec, out := post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
		"good":    []string{"r"},
		"bad":     []string{"z"},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("load status %d: %s", rec.Code, rec.Body.String())
	}
	a := analysisOf(t, out)
	if !strings.HasPrefix(a["message"].(string), "推荐测试 a") {
		t.Fatalf("message = %v", a["message"])
	}
	rec, out = post(t, mux, "/api/action", map[string]any{"kind": "test", "node": "a", "verdict": "pass"})
	if rec.Code != http.StatusOK {
		t.Fatalf("action status %d: %s", rec.Code, rec.Body.String())
	}
	a = analysisOf(t, out)
	cands := a["candidates"].([]any)
	if len(cands) != 2 || cands[0].(string) != "b" {
		t.Fatalf("after pass candidates = %v", cands)
	}
	hist := out["session"].(map[string]any)["history"].([]any)
	if len(hist) != 1 {
		t.Fatalf("history len = %d", len(hist))
	}
	ev := hist[0].(map[string]any)
	if ev["kind"] != "test" || ev["verdict"] != "pass" {
		t.Fatalf("history event = %v", ev)
	}
}

func TestHTTPRejectsInvalidGraph(t *testing.T) {
	_, mux := newTestServer(t)
	rec, out := post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"a": {"b"}, "b": {"a"}},
	})
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("cycle accepted: %d %v", rec.Code, out)
	}
	if !strings.Contains(out["error"].(string), "环") {
		t.Fatalf("error = %v", out["error"])
	}
}

func TestHTTPSaveAndReopenContinues(t *testing.T) {
	srv, mux := newTestServer(t)
	rec, out := post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
		"good":    []string{"r"},
		"bad":     []string{"z"},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("load: %d", rec.Code)
	}
	post(t, mux, "/api/action", map[string]any{"kind": "test", "node": "a", "verdict": "fail"})
	rec, out = post(t, mux, "/api/save", map[string]any{"note": "demo-inv"})
	if rec.Code != http.StatusOK {
		t.Fatalf("save: %d %v", rec.Code, out)
	}
	path := filepath.Join(srv.dataDir, "demo-inv.json")
	if _, err := os.Stat(path); err != nil {
		t.Fatalf("save file missing: %v", err)
	}

	// A fresh server (as after a restart) can reopen and continue.
	srv2 := &server{dataDir: srv.dataDir}
	mux2 := newMux(srv2)
	rec, out = post(t, mux2, "/api/open", map[string]any{"note": "demo-inv"})
	if rec.Code != http.StatusOK {
		t.Fatalf("open: %d %v", rec.Code, out)
	}
	a := analysisOf(t, out)
	if got := a["candidates"].([]any); len(got) != 1 || got[0].(string) != "a" {
		t.Fatalf("reopened candidates = %v", got)
	}
	// Continuing the investigation adds to the same history.
	post(t, mux2, "/api/skip", map[string]any{"kind": "skip", "node": "b"})
	rec, out = post(t, mux2, "/api/save", map[string]any{"note": "demo-inv"})
	if rec.Code != http.StatusOK {
		t.Fatalf("second save: %d", rec.Code)
	}
	hist := out["snapshot"].(map[string]any)["session"].(map[string]any)["history"].([]any)
	kinds := []string{}
	for _, h := range hist {
		kinds = append(kinds, h.(map[string]any)["kind"].(string))
	}
	if len(kinds) < 4 { // test, save, skip, save
		t.Fatalf("history kinds = %v", kinds)
	}
}

func TestHTTPGraphEditArchives(t *testing.T) {
	_, mux := newTestServer(t)
	post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "z": {"a"}},
		"good":    []string{"r"},
		"bad":     []string{"z"},
	})
	post(t, mux, "/api/action", map[string]any{"kind": "test", "node": "a", "verdict": "pass"})
	rec, out := post(t, mux, "/api/graph", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
		"note":    "图修改",
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("graph edit: %d %v", rec.Code, out)
	}
	a := analysisOf(t, out)
	if got := a["candidates"].([]any); len(got) != 0 {
		t.Fatalf("new graph should start without facts, got %v", got)
	}
	session := out["session"].(map[string]any)
	if session["graphVersion"].(float64) != 2 {
		t.Fatalf("graphVersion = %v", session["graphVersion"])
	}
	arch := false
	for _, h := range session["history"].([]any) {
		ev := h.(map[string]any)
		if ev["kind"] == "graph-edit" {
			if facts, ok := ev["facts"].(map[string]any); ok {
				if v, ok := facts["verdicts"].(map[string]any)["a"]; ok && v == "pass" {
					arch = true
				}
			}
		}
	}
	if !arch {
		t.Fatalf("old test result was not archived in history: %v", session["history"])
	}
}

func TestHTTPReleaseOracle(t *testing.T) {
	_, mux := newTestServer(t)
	rec, out := post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
		"good":    []string{"r"},
		"bad":     []string{"z"},
		"oracle":  map[string]string{"a": "pass", "b": "fail"},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("load: %d %v", rec.Code, out)
	}
	rel := out["releasable"].([]any)
	if len(rel) != 2 {
		t.Fatalf("releasable before release = %v", rel)
	}
	a := analysisOf(t, out)
	if got := a["candidates"].([]any); len(got) != 3 {
		t.Fatalf("oracle must not count as fact, candidates=%v", got)
	}
	rec, out = post(t, mux, "/api/release", map[string]any{"kind": "release", "node": "a"})
	if rec.Code != http.StatusOK {
		t.Fatalf("release: %d %v", rec.Code, out)
	}
	a = analysisOf(t, out)
	if got := a["candidates"].([]any); len(got) != 2 || got[0].(string) != "b" {
		t.Fatalf("after release candidates=%v", got)
	}
	if rel := out["releasable"].([]any); len(rel) != 1 {
		t.Fatalf("releasable after release = %v", rel)
	}
	hist := out["session"].(map[string]any)["history"].([]any)
	last := hist[len(hist)-1].(map[string]any)
	if last["kind"] != "release" || last["verdict"] != "pass" || last["decision"] == nil {
		t.Fatalf("release history = %v", last)
	}
}

func TestHTTPCancelIsNotSkip(t *testing.T) {
	_, mux := newTestServer(t)
	post(t, mux, "/api/load", map[string]any{
		"parents": map[string][]string{"r": {}, "a": {"r"}, "z": {"a"}},
		"good":    []string{"r"},
		"bad":     []string{"z"},
	})
	post(t, mux, "/api/cancel", map[string]any{"kind": "cancel", "node": "a"})

	req := httptest.NewRequest(http.MethodGet, "/api/state", nil)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	var out map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	a := analysisOf(t, out)
	if got := a["recommendation"].(map[string]any)["node"]; got != "a" {
		t.Fatalf("cancel must leave a testable, got %v", got)
	}
	rec2, out2 := post(t, mux, "/api/skip", map[string]any{"kind": "skip", "node": "a"})
	if rec2.Code != http.StatusOK {
		t.Fatalf("skip after cancel failed: %d %v", rec2.Code, out2)
	}
}
