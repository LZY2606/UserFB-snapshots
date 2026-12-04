package main

import (
	"io/fs"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"menubridge/internal/bridge"
)

// buildMux mirrors main()'s wiring: the API mux plus the embedded static
// handler mounted at GET /. Uses Recorder only (no listening socket), so it
// runs in environments where loopback bind is restricted.
func buildTestMux(t *testing.T) http.Handler {
	t.Helper()
	api := bridge.New()
	mux := api.Routes()
	sub, err := fs.Sub(webFS, "web")
	if err != nil {
		t.Fatalf("fs.Sub(web): %v", err)
	}
	mux.Handle("GET /", staticHandler(sub))
	return mux
}

func TestAPIRoutesTakePrecedenceOverStatic(t *testing.T) {
	mux := buildTestMux(t)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/api/health", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("health status = %d, body=%s", rec.Code, rec.Body.String())
	}
	if !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("health body unexpected: %s", rec.Body.String())
	}
}

func TestEmbeddedIndexServed(t *testing.T) {
	mux := buildTestMux(t)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("index status = %d", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.HasPrefix(ct, "text/html") {
		t.Fatalf("index content-type = %q", ct)
	}
	if !strings.Contains(rec.Body.String(), "菜单镜像 · 双面模拟器") {
		t.Fatal("index.html content missing expected title marker")
	}
}

func TestESModulesServedWithJavaScriptMIME(t *testing.T) {
	mux := buildTestMux(t)
	for _, p := range []string{"/app.mjs", "/core/menu-mirror.mjs", "/core/protocol.mjs", "/styles.css"} {
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, p, nil))
		if rec.Code != http.StatusOK {
			t.Fatalf("%s status = %d", p, rec.Code)
		}
	}
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/core/menu-mirror.mjs", nil))
	if ct := rec.Header().Get("Content-Type"); ct != "text/javascript; charset=utf-8" {
		t.Fatalf("mjs content-type = %q, want text/javascript; charset=utf-8", ct)
	}
	if !strings.Contains(rec.Body.String(), "class MenuMirror") {
		t.Fatal("served menu-mirror.mjs does not contain the real core class")
	}

	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/styles.css", nil))
	if ct := rec.Header().Get("Content-Type"); ct != "text/css; charset=utf-8" {
		t.Fatalf("css content-type = %q", ct)
	}
}

func TestUnknownStaticPath404(t *testing.T) {
	mux := buildTestMux(t)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/does-not-exist.txt", nil))
	if rec.Code != http.StatusNotFound {
		t.Fatalf("missing asset status = %d, want 404", rec.Code)
	}
}
