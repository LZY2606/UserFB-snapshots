package main

import (
	"io/fs"
	"net/http/httptest"
	"strings"
	"testing"

	"installwizard/internal/wiz"
)

// TestEmbeddedWebAssetsServed verifies the actual go:embed web/ tree (not a
// MapFS substitute) is wired to the Go server handler.
func TestEmbeddedWebAssetsServed(t *testing.T) {
	eng, err := wiz.NewEngine(wiz.Config{Root: t.TempDir(), PackageArg: "materials"})
	if err != nil {
		t.Fatal(err)
	}
	webSub, err := fs.Sub(webAssets, "web")
	if err != nil {
		t.Fatal(err)
	}
	srv := wiz.NewServer(eng, webSub)

	cases := []struct {
		path string
		want string
	}{
		{"/", "安全安装向导"},
		{"/app.js", "EventSource"},
		{"/styles.css", ".progress-bar"},
	}
	for _, tc := range cases {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest("GET", tc.path, nil)
		srv.Handler().ServeHTTP(rec, req)
		if rec.Code != 200 {
			t.Fatalf("GET %s => %d", tc.path, rec.Code)
		}
		if !strings.Contains(rec.Body.String(), tc.want) {
			t.Fatalf("GET %s 响应缺少 %q", tc.path, tc.want)
		}
	}

	rec := httptest.NewRecorder()
	req := httptest.NewRequest("GET", "/api/health", nil)
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("health => %d %s", rec.Code, rec.Body.String())
	}
}
