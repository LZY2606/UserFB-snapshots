package server

import (
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"testing"
)

func webRoot(t *testing.T) string {
	t.Helper()
	// The server package runs from internal/server; the repo web root is two up.
	for _, cand := range []string{filepath.Join("..", "..", "web"), "web"} {
		if _, err := os.Stat(filepath.Join(cand, "index.html")); err == nil {
			abs, _ := filepath.Abs(cand)
			return abs
		}
	}
	t.Skip("web directory not found")
	return ""
}

func TestUIAssetsServed(t *testing.T) {
	root := webRoot(t)
	h := newHarness(t)
	h.srv = New(h.ctl, root)

	for _, p := range []string{"/app.js", "/styles.css"} {
		req := httptest.NewRequest("GET", p, nil)
		rec := httptest.NewRecorder()
		h.srv.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s = %d", p, rec.Code)
		}
		if rec.Body.Len() == 0 {
			t.Fatalf("GET %s returned empty body", p)
		}
	}
	// "/" serves index.html directly; "/index.html" is a 301 redirect to "/".
	req := httptest.NewRequest("GET", "/", nil)
	rec := httptest.NewRecorder()
	h.srv.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "<title>") {
		t.Fatalf("GET / = %d, title present=%v", rec.Code, strings.Contains(rec.Body.String(), "<title>"))
	}
}

// TestUIAPIContractCrossCheck proves the browser's fetch paths all exist on the
// server and that the UI exposes the required training affordances.
func TestUIAPIContractCrossCheck(t *testing.T) {
	root := webRoot(t)
	js, err := os.ReadFile(filepath.Join(root, "app.js"))
	if err != nil {
		t.Fatal(err)
	}
	html, err := os.ReadFile(filepath.Join(root, "index.html"))
	if err != nil {
		t.Fatal(err)
	}

	routeRe := regexp.MustCompile(`(GET|POST) /api/([a-z]+)`)
	routes := map[string]string{}
	for _, m := range routeRe.FindAllStringSubmatch(string(mustRead(t, filepath.Join("server.go"))), -1) {
		routes[m[2]] = m[1]
	}
	callRe := regexp.MustCompile(`api\("?/api/([a-z]+)`) // matches api("/api/x")
	calls := map[string]bool{}
	for _, m := range regexp.MustCompile(`/api/([a-z]+)`).FindAllStringSubmatch(string(js), -1) {
		calls[m[1]] = true
	}
	var missing []string
	for route := range calls {
		if _, ok := routes[route]; !ok {
			missing = append(missing, route)
		}
	}
	sort.Strings(missing)
	if len(missing) > 0 {
		t.Fatalf("app.js calls unrouted APIs: %v (routes: %v)", missing, routes)
	}

	// Required training affordances in the HTML.
	required := []string{
		"实际图像",        // shows the real image after failure
		"不可逆",         // un-rollback-able wording
		"逐步",          // step-by-step
		"故障点",         // fault injection
		"重新规划",        // recovery replan
		"零写动作",        // zero-write proof
		"parity",      // parity shown
		"calibration", // calibration preserved
	}
	lower := string(html)
	for _, want := range required {
		if !strings.Contains(lower, want) {
			t.Errorf("index.html missing required text %q", want)
		}
	}

	// The JS must render the conflict explanation and the audit proof.
	for _, want := range []string{"conflictBits", "writesIssued", "imageDigestBefore", "conflict"} {
		if !strings.Contains(string(js), want) {
			t.Errorf("app.js missing %q handling", want)
		}
	}
	_ = callRe
}

func mustRead(t *testing.T, name string) []byte {
	t.Helper()
	b, err := os.ReadFile(name)
	if err != nil {
		t.Fatal(err)
	}
	return b
}
