package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func doRequest(t *testing.T, h http.Handler, method, target, body string) *httptest.ResponseRecorder {
	t.Helper()
	var r *http.Request
	if body != "" {
		r = httptest.NewRequest(method, target, strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
	} else {
		r = httptest.NewRequest(method, target, nil)
	}
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	return w
}

func TestHealth(t *testing.T) {
	h := newHandler(&receiptStore{})
	w := doRequest(t, h, http.MethodGet, "/api/health", "")
	if w.Code != http.StatusOK {
		t.Fatalf("health status = %d, want 200", w.Code)
	}
	var got map[string]any
	if err := json.Unmarshal(w.Body.Bytes(), &got); err != nil {
		t.Fatalf("health body not JSON: %v", err)
	}
	if got["ok"] != true || got["service"] != "mobile-viewport-shell" {
		t.Fatalf("unexpected health payload: %v", got)
	}
}

func TestIndexAndEmbeddedAssets(t *testing.T) {
	h := newHandler(&receiptStore{})

	w := doRequest(t, h, http.MethodGet, "/", "")
	if w.Code != http.StatusOK {
		t.Fatalf("index status = %d, want 200", w.Code)
	}
	html := w.Body.String()
	for _, want := range []string{
		`id="app"`,
		`id="pageScroll"`,
		`id="formScroll"`,
		`id="actionBar"`,
		`id="vpPanel"`,
		"js/viewport-core.mjs",
		"css/app.css",
		`visualViewport`,
	} {
		if !strings.Contains(html, want) {
			t.Errorf("index.html missing %q", want)
		}
	}

	for _, asset := range []string{"/js/viewport-core.mjs", "/js/app.mjs", "/js/sim-scenarios.mjs", "/css/app.css"} {
		w := doRequest(t, h, http.MethodGet, asset, "")
		if w.Code != http.StatusOK {
			t.Errorf("%s status = %d, want 200", asset, w.Code)
			continue
		}
		ct := w.Header().Get("Content-Type")
		if !strings.Contains(ct, "javascript") && asset != "/css/app.css" {
			t.Errorf("%s content-type = %q", asset, ct)
		}
	}

	core := doRequest(t, h, http.MethodGet, "/js/viewport-core.mjs", "").Body.String()
	for _, want := range []string{"export function planReveal", "export function createOrchestrator", "export function createScriptedEnv", "innerDelta"} {
		if !strings.Contains(core, want) {
			t.Errorf("viewport-core.mjs missing %q", want)
		}
	}
}

func TestReceiptsRoundTrip(t *testing.T) {
	store := &receiptStore{}
	h := newHandler(store)

	receipt := `{"source":"real:visualViewport","reason":"focus:f-note","targetId":"f-note","needed":30,"writes":[{"id":"formScroll","delta":20},{"id":"pageScroll","delta":10}],"caretAfter":{"bottom":450}}`
	w := doRequest(t, h, http.MethodPost, "/api/receipts", receipt)
	if w.Code != http.StatusCreated {
		t.Fatalf("POST receipt status = %d body=%s", w.Code, w.Body.String())
	}
	var posted map[string]any
	if err := json.Unmarshal(w.Body.Bytes(), &posted); err != nil || posted["seq"] != float64(1) {
		t.Fatalf("unexpected POST response: %s err=%v", w.Body.String(), err)
	}

	w = doRequest(t, h, http.MethodGet, "/api/receipts", "")
	if w.Code != http.StatusOK {
		t.Fatalf("GET receipts status = %d", w.Code)
	}
	var listed struct {
		Receipts []map[string]any `json:"receipts"`
	}
	if err := json.Unmarshal(w.Body.Bytes(), &listed); err != nil {
		t.Fatalf("receipts list not JSON: %v", err)
	}
	if len(listed.Receipts) != 1 {
		t.Fatalf("receipts count = %d, want 1", len(listed.Receipts))
	}
	if listed.Receipts[0]["source"] != "real:visualViewport" {
		t.Fatalf("receipt source not preserved: %v", listed.Receipts[0]["source"])
	}
	if listed.Receipts[0]["seq"] != float64(1) {
		t.Fatalf("receipt seq missing: %v", listed.Receipts[0]["seq"])
	}

	// Malformed JSON is a 400, not a crash.
	w = doRequest(t, h, http.MethodPost, "/api/receipts", "{not-json")
	if w.Code != http.StatusBadRequest {
		t.Fatalf("bad receipt status = %d, want 400", w.Code)
	}
}
