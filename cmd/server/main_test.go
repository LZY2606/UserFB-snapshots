package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"spreadsheet/internal/sheet"
)

func newTestServer(t *testing.T) *server {
	t.Helper()
	srv := &server{engine: sheet.New(20, 12), webDir: t.TempDir(), sample: filepath.Join("..", "..", "sample", "workbook.json")}
	if err := srv.loadSample(); err != nil {
		t.Fatalf("load sample: %v", err)
	}
	return srv
}

func postJSON(t *testing.T, h http.Handler, path, body string) map[string]any {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("%s: status %d: %s", path, rec.Code, rec.Body.String())
	}
	var out map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("%s: %v", path, err)
	}
	return out
}

func TestSampleWorkbookLoadsWithoutErrors(t *testing.T) {
	srv := newTestServer(t)
	state := srv.engine.State()
	if len(state.Arrays) != 4 {
		t.Fatalf("expected four arrays in sample, got %+v", state.Arrays)
	}
	for _, a := range state.Arrays {
		if a.State != "published" {
			t.Errorf("sample array %s should publish, got %+v", a.Source, a)
		}
	}
	bad := 0
	for _, v := range state.Cells {
		if v.Kind == "error" || v.Kind == "cycle" || v.Kind == "blocked" {
			t.Errorf("sample cell %s is %s: %s", v.Address, v.Kind, v.Error)
			bad++
		}
	}
	if bad > 0 {
		t.Fatalf("%d bad cells in sample", bad)
	}
	// Spot-check a reference that reads a spill cell.
	if got := state.Cells["B5"].Text; got != "38" {
		t.Errorf("B5 = %q, want 38", got)
	}
	if got := state.Cells["F5"].Text; got != "20" {
		t.Errorf("F5 = %q, want 20", got)
	}
}

func TestHTTPBlockedThenRecover(t *testing.T) {
	srv := newTestServer(t)
	mux := http.NewServeMux()
	mux.HandleFunc("/api/", srv.handleAPI)
	postJSON(t, mux, "/api/reset", `{}`)

	body := postJSON(t, mux, "/api/set", `{"addr":"B2","text":"9"}`)
	state := body["state"].(map[string]any)
	cells := state["cells"].(map[string]any)
	if cells["B2"].(map[string]any)["text"] != "9" {
		t.Fatalf("B2 not set: %v", cells["B2"])
	}

	body = postJSON(t, mux, "/api/set", `{"addr":"A1","text":"=SEQ(2,2,1)"}`)
	state = body["state"].(map[string]any)
	cells = state["cells"].(map[string]any)
	a1 := cells["A1"].(map[string]any)
	if a1["kind"] != "blocked" || a1["text"] != "阻挡B2" {
		t.Fatalf("A1 should be blocked: %v", a1)
	}
	if _, exists := cells["B1"]; exists {
		t.Errorf("B1 should have no residual view, got %v", cells["B1"])
	}

	body = postJSON(t, mux, "/api/clear", `{"addr":"B2"}`)
	state = body["state"].(map[string]any)
	cells = state["cells"].(map[string]any)
	for addr, want := range map[string]string{"A1": "1", "B1": "2", "A2": "3", "B2": "4"} {
		got := cells[addr].(map[string]any)["text"]
		if got != want {
			t.Errorf("%s = %v, want %s", addr, got, want)
		}
	}
}

func TestHTTPResultCellEditIsRejected(t *testing.T) {
	srv := newTestServer(t)
	mux := http.NewServeMux()
	mux.HandleFunc("/api/", srv.handleAPI)
	postJSON(t, mux, "/api/reset", `{}`)

	postJSON(t, mux, "/api/set", `{"addr":"A1","text":"=SEQ(2,2,1)"}`)
	body := postJSON(t, mux, "/api/set", `{"addr":"B2","text":"5"}`)
	out := body["outcome"].(map[string]any)
	if out["ok"] != false || out["code"] != "result-cell" || out["source"] != "A1" {
		t.Fatalf("expected result-cell rejection, got %v", out)
	}
	before := body["state"].(map[string]any)["undo"].(float64)
	body = postJSON(t, mux, "/api/set", `{"addr":"B2","text":"5"}`)
	after := body["state"].(map[string]any)["undo"].(float64)
	if after != before {
		t.Errorf("rejected edits changed undo depth %v -> %v", before, after)
	}
}

func TestHTTPMoveAndUndo(t *testing.T) {
	srv := newTestServer(t)
	mux := http.NewServeMux()
	mux.HandleFunc("/api/", srv.handleAPI)
	postJSON(t, mux, "/api/reset", `{}`)
	postJSON(t, mux, "/api/set", `{"addr":"A1","text":"=SEQ(2,2,1)"}`)
	body := postJSON(t, mux, "/api/move", `{"from":"A1","to":"C3"}`)
	out := body["outcome"].(map[string]any)
	if out["ok"] != true {
		t.Fatalf("move failed: %v", out)
	}
	state := body["state"].(map[string]any)
	cells := state["cells"].(map[string]any)
	if cells["D4"].(map[string]any)["source"] != "C3" {
		t.Errorf("D4 should be owned by C3: %v", cells["D4"])
	}
	body = postJSON(t, mux, "/api/undo", `{}`)
	out = body["outcome"].(map[string]any)
	if out["ok"] != true {
		t.Fatalf("undo failed: %v", out)
	}
	state = body["state"].(map[string]any)
	cells = state["cells"].(map[string]any)
	if cells["A1"].(map[string]any)["kind"] != "array" {
		t.Errorf("undo should restore A1: %v", cells["A1"])
	}
	if cells["C3"] != nil {
		t.Errorf("C3 should be empty after undo: %v", cells["C3"])
	}
}
