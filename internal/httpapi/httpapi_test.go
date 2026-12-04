package httpapi

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"testing/fstest"

	"componenttree/internal/model"
	"componenttree/internal/service"
)

// Tests drive the mux through httptest.ResponseRecorder so no TCP port is
// bound (the sandbox forbids local binding); the handler path is identical.
func TestAPIAndAssetsOverHTTP(t *testing.T) {
	svc := service.New()
	if err := svc.SeedDemo(); err != nil {
		t.Fatal(err)
	}
	assets := fstest.MapFS{
		"index.html": &fstest.MapFile{Data: []byte("<!doctype html>")},
	}
	mux := NewMux(svc, assets)

	// GET is rejected; only POST drives the API.
	get := httptest.NewRequest(http.MethodGet, "/api", nil)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, get)
	if rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("GET /api: want 405, got %d", rec.Code)
	}

	post := func(body string) map[string]any {
		t.Helper()
		r := httptest.NewRequest(http.MethodPost, "/api", strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		mux.ServeHTTP(w, r)
		var out struct {
			Result map[string]any `json:"result"`
			Error  string         `json:"error"`
		}
		if err := json.NewDecoder(w.Body).Decode(&out); err != nil {
			t.Fatalf("decode %q: %v", w.Body.String(), err)
		}
		if out.Error != "" {
			t.Fatalf("rpc error: %s", out.Error)
		}
		return out.Result
	}

	post(`{"method":"setIntent","params":{"nodeId":"p","intent":"include"}}`)
	held := post(`{"method":"expand","params":{"nodeId":"p"}}`)
	token, _ := held["token"].(string)
	if token == "" {
		t.Fatal("expand should return a held token over HTTP")
	}
	post(`{"method":"resolve","params":{"token":"` + token + `","specs":[{"id":"a","name":"A","kind":"component","hasChildren":false}]}}`)
	rel := post(`{"method":"release","params":{"token":"` + token + `"}}`)
	if rel["attached"] != true {
		t.Fatalf("release over HTTP: want attached=true, got %v", rel["attached"])
	}
	st := post(`{"method":"state"}`)
	nodes, _ := st["nodes"].(map[string]any)
	a, _ := nodes["a"].(map[string]any)
	if a == nil || a["effectiveIntent"] != string(model.IntentInclude) {
		t.Fatalf("child a should inherit include over HTTP, got %v", a)
	}

	// Static assets are served by the same mux (FileServer redirects
	// /index.html to /, so request the directory root).
	page := httptest.NewRequest(http.MethodGet, "/", nil)
	pageRec := httptest.NewRecorder()
	mux.ServeHTTP(pageRec, page)
	if pageRec.Code != http.StatusOK || !strings.Contains(pageRec.Body.String(), "doctype") {
		t.Fatalf("asset serving failed: code=%d body=%q", pageRec.Code, pageRec.Body.String())
	}
}
