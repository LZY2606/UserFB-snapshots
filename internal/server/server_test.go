package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"

	"boolmod/internal/core"
)

func newTestServer(t *testing.T) *Server {
	t.Helper()
	s := core.NewStore()
	if err := core.SeedInto(s); err != nil {
		t.Fatal(err)
	}
	return New(s)
}

func do(t *testing.T, h http.Handler, method, path string, body any) (int, map[string]any) {
	t.Helper()
	var buf bytes.Buffer
	if body != nil {
		if err := json.NewEncoder(&buf).Encode(body); err != nil {
			t.Fatal(err)
		}
	}
	req := httptest.NewRequest(method, path, &buf)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	out := map[string]any{}
	if rec.Body.Len() > 0 {
		if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
			t.Fatalf("invalid JSON %q: %v", rec.Body.String(), err)
		}
	}
	return rec.Code, out
}

func TestHTTPLibraryAndCompare(t *testing.T) {
	h := newTestServer(t).Handler()
	code, body := do(t, h, http.MethodGet, "/api/library", nil)
	if code != http.StatusOK || body["ok"] != true {
		t.Fatalf("library: %d %v", code, body)
	}
	code, body = do(t, h, http.MethodPost, "/api/compare", map[string]string{"old": "m@1", "new": "m@2"})
	if code != http.StatusOK {
		t.Fatalf("compare status %d", code)
	}
	data := body["data"].(map[string]any)
	if data["equivalent"] != false {
		t.Fatalf("expected mismatch: %v", data)
	}
	ce := data["counterexample"].([]any)
	bits := ""
	for _, b := range ce {
		bits += strconv.Itoa(int(b.(map[string]any)["bit"].(float64)))
	}
	if bits != "01" {
		t.Fatalf("counterexample over HTTP must be 01, got %s", bits)
	}
}

func TestHTTPRebindRejectionIs422(t *testing.T) {
	h := newTestServer(t).Handler()
	code, body := do(t, h, http.MethodPost, "/api/rebind", map[string]any{
		"moduleId": "host", "version": 1,
		"changes": []map[string]string{{"nodeId": "z", "fullId": "q@2"}},
	})
	if code != http.StatusUnprocessableEntity || body["ok"] != false {
		t.Fatalf("expected 422 rejection, got %d %v", code, body)
	}
	probs := body["error"].(map[string]any)["problems"].([]any)
	if !strings.Contains(probs[0].(map[string]any)["code"].(string), "rebind.port.removed") {
		t.Fatalf("unexpected problem: %v", probs)
	}
}

func TestHTTPStaticIndex(t *testing.T) {
	h := newTestServer(t).Handler()
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "层级布尔模块编辑器") {
		t.Fatalf("static index not served: %d", rec.Code)
	}
}

func TestHTTPCommitAndEval(t *testing.T) {
	h := newTestServer(t).Handler()
	draft := map[string]any{
		"moduleId": "httptestmod",
		"ports": []map[string]any{
			{"id": "a", "name": "a", "dir": "in"},
			{"id": "y", "name": "y", "dir": "out"},
		},
		"nodes": []map[string]any{{"id": "n", "kind": "gate", "gate": "NOT", "pos": map[string]float64{"x": 1, "y": 1}}},
		"wires": []map[string]string{
			{"srcNode": "", "srcPort": "a", "dstNode": "n", "dstPort": "in1"},
			{"srcNode": "n", "srcPort": "out", "dstNode": "", "dstPort": "y"},
		},
	}
	code, body := do(t, h, http.MethodPost, "/api/commit", map[string]any{"version": draft})
	if code != http.StatusOK {
		t.Fatalf("commit: %d %v", code, body)
	}
	code, body = do(t, h, http.MethodPost, "/api/eval", map[string]any{
		"full": "httptestmod@1", "input": map[string]bool{"a": true},
	})
	if code != http.StatusOK || body["data"].(map[string]any)["outputs"].(map[string]any)["y"] != false {
		t.Fatalf("NOT(true) must be false over HTTP: %d %v", code, body)
	}
}
