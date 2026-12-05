package server

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"editor/internal/store"
)

func newServer(t *testing.T) (*Server, *store.Store) {
	t.Helper()
	docs, err := store.New(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	web := t.TempDir()
	if err := os.WriteFile(filepath.Join(web, "index.html"), []byte("<!doctype html><title>test</title>"), 0o644); err != nil {
		t.Fatal(err)
	}
	srv, err := New(web, docs)
	if err != nil {
		t.Fatal(err)
	}
	return srv, docs
}

func do(t *testing.T, srv http.Handler, method, path, body string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, path, strings.NewReader(body))
	rec := httptest.NewRecorder()
	srv.ServeHTTP(rec, req)
	return rec
}

func TestSaveRejectsInconsistentDocument(t *testing.T) {
	srv, _ := newServer(t)
	rec := do(t, srv, http.MethodPut, "/api/docs/demo",
		`{"schema":1,"id":"demo","rules":[{"id":"r","source":"x","cells":"abcd"}],"text":"x","choices":[]}`)
	if rec.Code != http.StatusUnprocessableEntity {
		t.Fatalf("status = %d, want 422: %s", rec.Code, rec.Body)
	}
}

func TestSaveAndReopenKeepsChoices(t *testing.T) {
	srv, _ := newServer(t)
	body := `{"schema":1,"id":"demo","rules":[{"id":"ab","source":"ab","cells":"⠁","priority":0,"wholeWord":false}],
		"text":"ab","choices":[{"cells":"⠁","source":"x","candidates":["ab","x"],"decidedAt":"2026-12-05T00:00:00Z"}]}`
	rec := do(t, srv, http.MethodPut, "/api/docs/demo", body)
	if rec.Code != http.StatusOK {
		t.Fatalf("save status = %d: %s", rec.Code, rec.Body)
	}
	rec = do(t, srv, http.MethodGet, "/api/docs/demo", "")
	if rec.Code != http.StatusOK {
		t.Fatalf("load status = %d", rec.Code)
	}
	var doc store.Document
	if err := json.Unmarshal(rec.Body.Bytes(), &doc); err != nil {
		t.Fatal(err)
	}
	if doc.Text != "ab" || len(doc.Choices) != 1 || doc.Choices[0].Source != "x" || doc.Choices[0].Cells != "⠁" {
		t.Fatalf("reopened document inconsistent: %+v", doc)
	}
	if doc.Revision != 1 {
		t.Fatalf("revision = %d, want 1", doc.Revision)
	}
}

func TestStaticPathTraversalRejected(t *testing.T) {
	srv, _ := newServer(t)
	rec := do(t, srv, http.MethodGet, "/../go.mod", "")
	// http.ServeMux redirects a path containing ".." (307); the redirect target
	// is cleaned, and a request that arrives with ".." is rejected by the
	// handler. Assert either outcome is a refusal to serve the file.
	if rec.Code == http.StatusOK {
		t.Fatalf("traversal served file: %s", rec.Body)
	}
	// A literal ".." segment that reaches the handler must be rejected.
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	req.URL.Path = "/../go.mod"
	rec = httptest.NewRecorder()
	srv.handleStatic(rec, req) // bypass mux redirect to test handler defense
	if rec.Code != http.StatusBadRequest && rec.Code != http.StatusNotFound {
		t.Fatalf("literal traversal status = %d", rec.Code)
	}
}

func TestSavedDocumentExposesRulesVersion(t *testing.T) {
	srv, _ := newServer(t)
	body := `{"schema":1,"id":"demo","rules":[{"id":"a","source":"ab","cells":"⠁","priority":2,"wholeWord":true}],"text":"ab","choices":[]}`
	rec := do(t, srv, http.MethodPut, "/api/docs/demo", body)
	if rec.Code != http.StatusOK {
		t.Fatalf("save status = %d: %s", rec.Code, rec.Body)
	}
	rec = do(t, srv, http.MethodGet, "/api/docs/demo", "")
	var doc struct {
		RulesVersion string `json:"rulesVersion"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &doc); err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(doc.RulesVersion, "sha256:") {
		t.Fatalf("rulesVersion missing or wrong: %q", doc.RulesVersion)
	}
}
