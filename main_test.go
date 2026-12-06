package main

import (
	"io/fs"
	"net/http/httptest"
	"strings"
	"testing"

	"menusim/internal/server"
)

// TestEmbeddedWebAssets verifies the embedded web tree contains every page and
// module the browser needs, that the static handler serves them with the right
// status/MIME, and that the page wiring scripts use same-directory imports
// (they live in /assets alongside the core modules).
func TestEmbeddedWebAssets(t *testing.T) {
	sub, err := fs.Sub(webEmbed, "web")
	if err != nil {
		t.Fatalf("fs.Sub: %v", err)
	}
	app := server.New(sub)

	paths := []string{
		"/", "/document.html", "/menu.html", "/control.html",
		"/assets/styles.css",
		"/assets/api.js", "/assets/commands.js", "/assets/actors.js",
		"/assets/menu-sync.js", "/assets/document-model.js", "/assets/scenarios.js",
		"/assets/document.js", "/assets/menu.js", "/assets/control.js",
	}
	var jsCT string
	for _, p := range paths {
		req := httptest.NewRequest("GET", p, nil)
		rec := httptest.NewRecorder()
		app.Handler().ServeHTTP(rec, req)
		if rec.Code != 200 {
			t.Errorf("GET %s -> status %d (body %.120s)", p, rec.Code, rec.Body.String())
			continue
		}
		if strings.HasSuffix(p, ".js") && !strings.Contains(rec.Header().Get("Content-Type"), "javascript") {
			t.Errorf("GET %s Content-Type = %q, want javascript", p, rec.Header().Get("Content-Type"))
		}
		if p == "/assets/document.js" {
			jsCT = rec.Header().Get("Content-Type")
		}
	}
	if !strings.Contains(jsCT, "javascript") {
		t.Fatalf("document.js content-type = %q", jsCT)
	}

	for name, wantImport := range map[string]string{
		"assets/document.js": "from './api.js'",
		"assets/menu.js":     "from './api.js'",
		"assets/control.js":  "from './api.js'",
	} {
		raw, err := fs.ReadFile(sub, name)
		if err != nil {
			t.Fatalf("read %s: %v", name, err)
		}
		text := string(raw)
		if strings.Contains(text, "./assets/") {
			t.Errorf("%s still references ./assets/ (wrong for a file inside /assets)", name)
		}
		if !strings.Contains(text, wantImport) {
			t.Errorf("%s missing same-dir import %s", name, wantImport)
		}
	}

	// The HTML pages must reference the wiring modules under /assets/.
	for _, page := range []string{"document.html", "menu.html", "control.html"} {
		raw, err := fs.ReadFile(sub, page)
		if err != nil {
			t.Fatalf("read %s: %v", page, err)
		}
		want := `/assets/` + strings.TrimSuffix(page, ".html") + `.js`
		if !strings.Contains(string(raw), want) {
			t.Errorf("%s does not load %s", page, want)
		}
	}
}
