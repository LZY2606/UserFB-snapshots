package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"notebook/internal/notebook"
)

func newServer(t *testing.T) (*server, *http.ServeMux) {
	t.Helper()
	s := &server{engine: notebook.NewEngine(), data: filepath.Join(t.TempDir(), "nb.json")}
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.Dir("../../web")))
	mux.HandleFunc("/api/state", s.state)
	mux.HandleFunc("/api/cells", s.cells)
	mux.HandleFunc("/api/cells/", s.cell)
	mux.HandleFunc("/api/run", s.run)
	mux.HandleFunc("/api/cancel", s.cancel)
	mux.HandleFunc("/api/release", s.release)
	mux.HandleFunc("/api/save", s.save)
	mux.HandleFunc("/api/reload", s.reload)
	mux.HandleFunc("/api/seed", s.seed)
	mux.HandleFunc("/api/runs/", s.runByID)
	return s, mux
}

func do(t *testing.T, mux *http.ServeMux, method, path, body string) (int, map[string]any) {
	t.Helper()
	req := httptest.NewRequest(method, path, strings.NewReader(body))
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	var out map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	return rec.Code, out
}

func TestAPIWorkflow(t *testing.T) {
	s, mux := newServer(t)
	// The HTTP API creates auto-ID cells; tests that need fixed IDs use the
	// engine directly.
	if code, _ := do(t, mux, "POST", "/api/cells", `{"expr":"1","delay":"0"}`); code != 201 {
		t.Fatalf("add a: %d", code)
	}
	if code, _ := do(t, mux, "POST", "/api/cells", `{"expr":"c1+1","delay":"250"}`); code != 201 {
		t.Fatalf("add b: %d", code)
	}
	code, body := do(t, mux, "POST", "/api/run", `{"target":"c2"}`)
	if code != 200 || body["runId"] == "" {
		t.Fatalf("run b: %d %v", code, body)
	}
	// 0 bucket holds a's reply; releasing 0 must not complete b's 250 task.
	_, body = do(t, mux, "POST", "/api/release", `{"bucket":"0"}`)
	st := body["state"].(map[string]any)
	cell := findCell(st, "c2")
	if cell["status"] != "running" {
		t.Fatalf("b should still be running: %v", cell)
	}
	_, body = do(t, mux, "POST", "/api/release", `{"bucket":"250"}`)
	st = body["state"].(map[string]any)
	cell = findCell(st, "c2")
	if cell["status"] != "latest" {
		t.Fatalf("b should be latest: %v", cell)
	}
	// Cycle surfaces as JSON with kind=cycle.
	if code, body := do(t, mux, "PATCH", "/api/cells/c1", `{"expr":"c2+1"}`); code != 200 {
		t.Fatalf("patch a: %d %v", code, body)
	}
	code, body = do(t, mux, "POST", "/api/run", `{"target":"c1"}`)
	if code != 409 {
		t.Fatalf("cycle run code %d", code)
	}
	errObj := body["error"].(map[string]any)
	if errObj["kind"] != "cycle" {
		t.Fatalf("expected cycle, got %v", errObj)
	}
	// Save then reload: expressions and history; no live state.
	if code, _ := do(t, mux, "POST", "/api/save", `{}`); code != 200 {
		t.Fatalf("save %d", code)
	}
	// The saved notebook has the cycle expression; reload it verbatim.
	code, body = do(t, mux, "POST", "/api/reload", `{}`)
	if code != 200 {
		t.Fatalf("reload %d %v", code, body)
	}
	st = body["state"].(map[string]any)
	if findCell(st, "c1")["expr"] != "c2+1" {
		t.Fatalf("reload lost expression: %v", findCell(st, "c1"))
	}
	if len(st["runs"].([]any)) != 0 || len(st["tasks"].([]any)) != 0 {
		t.Fatalf("reload restored live state: %v", st)
	}
	if _, err := os.Stat(s.data); err != nil {
		t.Fatal("save file missing")
	}
	// Static editor is served (the file server redirects index.html to "/",
	// which is normal browser behaviour).
	for _, f := range []string{"/", "/app.js", "/style.css"} {
		req := httptest.NewRequest("GET", f, nil)
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		if rec.Code != 200 {
			t.Fatalf("%s %d", f, rec.Code)
		}
	}
}

func findCell(st map[string]any, id string) map[string]any {
	cells, _ := st["cells"].([]any)
	for _, x := range cells {
		c := x.(map[string]any)
		if c["id"] == id {
			return c
		}
	}
	return nil
}

func TestSeedOnlyWhenEmpty(t *testing.T) {
	_, mux := newServer(t)
	code, body := do(t, mux, "POST", "/api/seed", `{}`)
	if code != 200 || body["seeded"] != true {
		t.Fatalf("seed: %d %v", code, body)
	}
	if code, body := do(t, mux, "POST", "/api/seed", `{}`); code != 200 || body["seeded"] != false {
		t.Fatalf("second seed: %d %v", code, body)
	}
}
