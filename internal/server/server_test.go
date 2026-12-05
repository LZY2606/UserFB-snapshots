package server_test

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"borrowcheck/internal/server"
)

func postJSON(t *testing.T, h http.Handler, path string, body any) *httptest.ResponseRecorder {
	t.Helper()
	b, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, path, bytes.NewReader(b))
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestCheckAndReplayHandlers(t *testing.T) {
	webDir := filepath.Join("..", "..", "web")
	if _, err := os.Stat(webDir); err != nil {
		t.Skipf("web dir not present yet: %v", err)
	}
	h := server.New(webDir).Handler()

	// Normal material case through the HTTP handler.
	casesBytes, err := os.ReadFile(filepath.Join("..", "..", "materials", "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var casesDoc struct {
		Cases []struct {
			Name  string         `json:"name"`
			Input map[string]any `json:"input"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(casesBytes, &casesDoc); err != nil {
		t.Fatal(err)
	}
	var counter map[string]any
	for _, c := range casesDoc.Cases {
		if c.Name == "counterexample" {
			counter = c.Input
		}
	}
	if counter == nil {
		t.Fatal("counterexample case missing")
	}

	rec := postJSON(t, h, "/api/check", counter)
	if rec.Code != http.StatusOK {
		t.Fatalf("check status=%d body=%s", rec.Code, rec.Body.String())
	}
	var rep struct {
		Diagnostics []struct {
			Loc     int    `json:"loc"`
			Code    string `json:"code"`
			Witness struct {
				ProgramHash string          `json:"programHash"`
				Assignment  map[string]bool `json:"assignment"`
			} `json:"witness"`
		} `json:"diagnostics"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &rep); err != nil {
		t.Fatal(err)
	}
	if len(rep.Diagnostics) != 1 || rep.Diagnostics[0].Loc != 3 {
		t.Fatalf("unexpected diagnostics: %s", rec.Body.String())
	}
	d := rep.Diagnostics[0]

	// Replay with the matching witness.
	replayReq := map[string]any{
		"program": counter,
		"loc":     d.Loc,
		"witness": map[string]any{
			"programHash": d.Witness.ProgramHash,
			"assignment":  d.Witness.Assignment,
		},
	}
	rec2 := postJSON(t, h, "/api/replay", replayReq)
	if rec2.Code != http.StatusOK {
		t.Fatalf("replay status=%d body=%s", rec2.Code, rec2.Body.String())
	}
	var verdict map[string]any
	if err := json.Unmarshal(rec2.Body.Bytes(), &verdict); err != nil {
		t.Fatal(err)
	}
	if verdict["stale"] == true || verdict["reproduces"] != true {
		t.Fatalf("expected fresh reproducing verdict, got %s", rec2.Body.String())
	}

	// Edit the program (change the violated instruction) and reuse the old
	// witness hash: the server must refuse it as stale.
	edited := map[string]any{
		"program": []any{"own A", "mut A as p", "mut p as c", "write c", "end c", "write p"},
	}
	staleReq := map[string]any{
		"program": edited,
		"loc":     d.Loc,
		"witness": map[string]any{
			"programHash": d.Witness.ProgramHash,
			"assignment":  map[string]bool{},
		},
	}
	rec3 := postJSON(t, h, "/api/replay", staleReq)
	var stale map[string]any
	_ = json.Unmarshal(rec3.Body.Bytes(), &stale)
	if stale["stale"] != true {
		t.Fatalf("old witness against edited program must be stale, got %s", rec3.Body.String())
	}

	// Trace handler.
	rec4 := postJSON(t, h, "/api/trace", map[string]any{"program": counter, "assignment": map[string]bool{}})
	if rec4.Code != http.StatusOK || !strings.Contains(rec4.Body.String(), `"steps"`) {
		t.Fatalf("trace handler failed: %d %s", rec4.Code, rec4.Body.String())
	}

	// Parse error -> 400.
	bad := postJSON(t, h, "/api/check", map[string]any{"program": []any{"bogus op"}})
	if bad.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 for bad instruction, got %d", bad.Code)
	}

	// Static index served.
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, req)
	if rr.Code != http.StatusOK || !strings.Contains(rr.Body.String(), "借用图路径敏感检查器") {
		t.Fatalf("index should be served, code=%d len=%d", rr.Code, rr.Body.Len())
	}
}
