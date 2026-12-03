package web

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestEmbedAssetsPresent(t *testing.T) {
	for _, name := range []string{"index.html", "styles.css", "app.js"} {
		f, err := FS.Open(name)
		if err != nil {
			t.Fatalf("embedded asset %s missing: %v", name, err)
		}
		_ = f.Close()
	}
}

func TestFileServerServesUI(t *testing.T) {
	handler := http.FileServer(http.FS(FS))

	cases := []struct {
		path     string
		wantText string
	}{
		{"/", "文档宏安全工作台"},
		{"/app.js", "runPreview"},
		{"/styles.css", ".macro-editor"},
	}
	for _, tc := range cases {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest("GET", tc.path, nil)
		handler.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Errorf("GET %s status = %d", tc.path, rec.Code)
			continue
		}
		if !strings.Contains(rec.Body.String(), tc.wantText) {
			t.Errorf("GET %s body missing %q", tc.path, tc.wantText)
		}
	}
}
