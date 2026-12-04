package main

import (
	"net/http/httptest"
	"strings"
	"testing"

	"intranet-wizard/internal/server"
	"intranet-wizard/internal/wizard"
)

// TestEmbeddedWebUIServed verifies that the real //go:embed web assets are
// wired through the server and the browser entry points are reachable.
func TestEmbeddedWebUIServed(t *testing.T) {
	root := t.TempDir()
	hub := server.NewHub()
	eng, err := wizard.Open(root, hub.Publish)
	if err != nil {
		t.Fatal(err)
	}
	srv := server.New(eng, hub, webEmbed)
	h := server.SecurityHeaders(srv.Handler())

	for _, target := range []string{"/", "/app.js", "/styles.css"} {
		req := httptest.NewRequest("GET", target, nil)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		if rec.Code != 200 {
			t.Fatalf("GET %s -> %d", target, rec.Code)
		}
	}

	idx := httptest.NewRequest("GET", "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, idx)
	body := rec.Body.String()
	if !strings.Contains(body, "安装向导") || !strings.Contains(body, "/app.js") {
		t.Fatalf("index.html does not look like the wizard UI:\n%.400s", body)
	}

	js := httptest.NewRequest("GET", "/app.js", nil)
	rec2 := httptest.NewRecorder()
	h.ServeHTTP(rec2, js)
	if !strings.Contains(rec2.Body.String(), "/api/events") || !strings.Contains(rec2.Body.String(), "compare") {
		t.Fatal("app.js missing expected API wiring")
	}
}
