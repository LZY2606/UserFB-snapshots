package wb

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"docmacro/internal/web"
)

// 验证 mux 的 catch-all GET / 把嵌入的浏览器界面与静态资源正确送出。
func TestWebUIRoutesThroughMux(t *testing.T) {
	s, _, _ := newTestServer(t)
	s.webFS = web.FS

	for _, tc := range []struct {
		path     string
		wantCode int
		wantText string
	}{
		{"/", http.StatusOK, "文档宏安全工作台"},
		{"/app.js", http.StatusOK, "runPreview"},
		{"/styles.css", http.StatusOK, ".plan-card"},
		{"/api/unknown", http.StatusNotFound, "未知 API"},
	} {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest("GET", tc.path, nil)
		s.Handler().ServeHTTP(rec, req)
		if rec.Code != tc.wantCode {
			t.Errorf("GET %s status = %d want %d", tc.path, rec.Code, tc.wantCode)
			continue
		}
		if !strings.Contains(rec.Body.String(), tc.wantText) {
			t.Errorf("GET %s body missing %q", tc.path, tc.wantText)
		}
	}
}
