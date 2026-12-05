package server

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

// TestHandlerEndToEnd exercises the real HTTP handler stack (routing,
// embedded assets, JSON API, core apply/undo) via ResponseRecorder
// without binding a TCP socket.
func TestHandlerEndToEnd(t *testing.T) {
	root := t.TempDir()
	stateDir := filepath.Join(root, "state")
	mustWrite(t, filepath.Join(root, "base.conf"), "head\nx\ntail\n")
	mustWrite(t, filepath.Join(root, "work.conf"), "new\nhead\nx\ntail\n")
	mustWrite(t, filepath.Join(root, "patch.json"), `{"hunks":[[2,"x","y"]]}`)

	srv := New(root, stateDir)
	h := srv.Handler()

	// Embedded UI shell and script are served.
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "本地补丁审阅器") {
		body := rec.Body.String()
		if len(body) > 200 {
			body = body[:200]
		}
		t.Fatalf("GET / status=%d body prefix=%q", rec.Code, body)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/html") {
		t.Fatalf("index content-type=%q", ct)
	}

	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "runAnalyze") {
		t.Fatalf("GET /app.js status=%d", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "javascript") {
		t.Fatalf("/app.js content-type=%q (nosniff would block execution)", ct)
	}

	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/styles.css", nil))
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), ":root") {
		t.Fatalf("GET /styles.css status=%d", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/css") {
		t.Fatalf("/styles.css content-type=%q", ct)
	}
	if csp := rec.Header().Get("Content-Security-Policy"); !strings.Contains(csp, "script-src 'self'") {
		t.Fatalf("CSP header missing script-src 'self': %q", csp)
	}

	// Health.
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/health", nil))
	var health map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &health); err != nil || health["ok"] != true {
		t.Fatalf("health body=%s err=%v", rec.Body.String(), err)
	}

	// Tree lists the fixtures.
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/tree", nil))
	var tree struct {
		Entries []struct {
			Path string `json:"path"`
			Dir  bool   `json:"dir"`
		} `json:"entries"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &tree); err != nil {
		t.Fatal(err)
	}
	foundPatch := false
	for _, e := range tree.Entries {
		if e.Path == "patch.json" {
			foundPatch = true
		}
	}
	if !foundPatch {
		t.Fatalf("tree missing patch.json: %+v", tree.Entries)
	}

	// Plan via JSON API with relative paths anchored at root.
	planBody := map[string]any{
		"basePath": "base.conf", "workPath": "work.conf", "patchPath": "patch.json",
	}
	rec = postJSON(t, h, "/api/plan", planBody)
	var plan map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &plan); err != nil {
		t.Fatalf("plan json: %s err=%v", rec.Body.String(), err)
	}
	hp := plan["hunkPlans"].([]any)[0].(map[string]any)
	if hp["status"] != "resolved" {
		t.Fatalf("hunk status=%v message=%v", hp["status"], hp["message"])
	}
	target := hp["target"].(map[string]any)
	if target["start"].(float64) != 3 || target["end"].(float64) != 3 {
		t.Fatalf("target=%v want [3,3]", target)
	}

	// File endpoint.
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/file?path=work.conf", nil))
	var fileView map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &fileView); err != nil {
		t.Fatal(err)
	}
	lines := fileView["lines"].([]any)
	if lines[2].(map[string]any)["text"] != "x" {
		t.Fatalf("file line 3 = %v", lines[2])
	}

	// Apply through the API.
	rec = postJSON(t, h, "/api/apply", planBody)
	var receipt map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &receipt); err != nil {
		t.Fatal(err)
	}
	if receipt["ok"] != true {
		t.Fatalf("apply receipt=%s", rec.Body.String())
	}
	got, _ := os.ReadFile(filepath.Join(root, "work.conf"))
	if string(got) != "new\nhead\ny\ntail\n" {
		t.Fatalf("work after apply=%q", got)
	}

	// Undo through the API restores bytes.
	rec = postJSON(t, h, "/api/undo", map[string]any{"workPath": "work.conf"})
	var undo map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &undo); err != nil {
		t.Fatal(err)
	}
	if undo["ok"] != true {
		t.Fatalf("undo receipt=%s", rec.Body.String())
	}
	restored, _ := os.ReadFile(filepath.Join(root, "work.conf"))
	if !bytes.Equal(restored, []byte("new\nhead\nx\ntail\n")) {
		t.Fatalf("restored=%q", restored)
	}
}

func postJSON(t *testing.T, h http.Handler, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	data, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodPost, target, bytes.NewReader(data))
	req.Header.Set("Content-Type", "application/json")
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("POST %s status=%d body=%s", target, rec.Code, rec.Body.String())
	}
	return rec
}

func mustWrite(t *testing.T, path, content string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte(content), 0o644); err != nil {
		t.Fatal(err)
	}
}
