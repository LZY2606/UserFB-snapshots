package server

import (
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"testing/fstest"
)

func testFS() fstest.MapFS {
	return fstest.MapFS{
		"index.html": &fstest.MapFile{Data: []byte("<html>ok</html>")},
	}
}

func newHandler() http.Handler { return New(testFS()) }

func TestStateAndActions(t *testing.T) {
	handler := newHandler()
	get := func(path string) string {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest("GET", path, nil)
		handler.ServeHTTP(rec, req)
		return rec.Body.String()
	}
	post := func(body string) string {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest("POST", "/api/action", strings.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
		handler.ServeHTTP(rec, req)
		return rec.Body.String()
	}

	state := get("/api/state")
	if !strings.Contains(state, `"cells"`) {
		t.Fatalf("state missing cells: %s", state)
	}
	if !strings.Contains(state, `"F3":{"text":"18"`) {
		t.Fatalf("sample not preloaded: %s", state)
	}
	if out := post(`{"op":"edit","cell":"B2","text":"9"}`); !strings.Contains(out, "数组结果格") {
		t.Fatalf("result-cell edit not rejected: %s", out)
	}
	if out := post(`{"op":"reset"}`); !strings.Contains(out, `"ok":true`) {
		t.Fatalf("reset failed: %s", out)
	}
}

func TestStaticFilesAndUnknownPath(t *testing.T) {
	handler := newHandler()
	rec := httptest.NewRecorder()
	handler.ServeHTTP(rec, httptest.NewRequest("GET", "/", nil))
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "ok") {
		t.Fatalf("index not served: %d %s", rec.Code, rec.Body.String())
	}
	rec = httptest.NewRecorder()
	handler.ServeHTTP(rec, httptest.NewRequest("GET", "/missing", nil))
	if rec.Code != 404 {
		t.Fatalf("missing path code = %d, want 404", rec.Code)
	}
}

var _ = io.Copy
