package main

import (
	"io/fs"
	"net/http"
	"net/http/httptest"
	"regexp"
	"sort"
	"strings"
	"testing"
)

// Every element ID the UI script looks up must exist in the served HTML.
func TestUIAssetsConsistent(t *testing.T) {
	sub, err := fs.Sub(webFS, "web")
	if err != nil {
		t.Fatal(err)
	}
	htmlBytes, err := fs.ReadFile(sub, "index.html")
	if err != nil {
		t.Fatal(err)
	}
	jsBytes, err := fs.ReadFile(sub, "app.js")
	if err != nil {
		t.Fatal(err)
	}
	cssBytes, err := fs.ReadFile(sub, "style.css")
	if err != nil {
		t.Fatal(err)
	}
	if len(htmlBytes) == 0 || len(jsBytes) == 0 || len(cssBytes) == 0 {
		t.Fatal("embedded web assets are empty")
	}

	idRefs := regexp.MustCompile(`\$\(['"]([a-zA-Z0-9_-]+)['"]\)`).FindAllStringSubmatch(string(jsBytes), -1)
	ids := map[string]bool{}
	for _, m := range idRefs {
		ids[m[1]] = true
	}
	if len(ids) == 0 {
		t.Fatal("no element lookups found")
	}
	var missing []string
	for id := range ids {
		if !strings.Contains(string(htmlBytes), `id="`+id+`"`) {
			missing = append(missing, id)
		}
	}
	sort.Strings(missing)
	if len(missing) > 0 {
		t.Fatalf("app.js references missing element IDs: %v", missing)
	}
	if !strings.Contains(string(htmlBytes), "app.js") || !strings.Contains(string(htmlBytes), "style.css") {
		t.Fatal("index.html must load app.js and style.css")
	}
}

func TestUIHasNoExternalResources(t *testing.T) {
	sub, _ := fs.Sub(webFS, "web")
	for _, name := range []string{"index.html", "app.js", "style.css"} {
		data, err := fs.ReadFile(sub, name)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		text := string(data)
		for _, bad := range []string{"http://", "https://", "//cdn", "fetch('http"} {
			// SVG namespace URIs are harmless and not fetched.
			if bad == "http://" && strings.Contains(text, "http://www.w3.org/2000/svg") {
				continue
			}
			if strings.Contains(text, bad) {
				t.Fatalf("%s contains external reference %q", name, bad)
			}
		}
	}
}

func TestUIServedWithCSP(t *testing.T) {
	srv := &server{}
	mux := newMux(srv)
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / = %d", rec.Code)
	}
	csp := rec.Header().Get("Content-Security-Policy")
	if !strings.Contains(csp, "default-src 'none'") || !strings.Contains(csp, "connect-src 'self'") {
		t.Fatalf("unexpected CSP: %q", csp)
	}
	if !strings.Contains(rec.Body.String(), "提交图回归定位") {
		t.Fatal("index page not served")
	}
}
