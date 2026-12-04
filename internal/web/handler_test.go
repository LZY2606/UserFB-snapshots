package web

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// TestAppHandlerServesFrontend 验证完整应用路由：静态前端资源与 JSON API
// 都由同一个 AppHandler 提供，且无需监听端口（httptest.NewRecorder）。
func TestAppHandlerServesFrontend(t *testing.T) {
	sess, err := NewDefaultSession()
	if err != nil {
		t.Fatal(err)
	}
	h := sess.AppHandler()

	staticFiles := map[string]string{
		"/":           "<title>热替换教学调试器</title>",
		"/app.js":     "frameSource",
		"/model.js":   "activeVersionMismatch",
		"/styles.css": ".source",
	}
	for path, want := range staticFiles {
		req := httptest.NewRequest(http.MethodGet, path, nil)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s 期望 200，实际 %d", path, rec.Code)
		}
		if !strings.Contains(rec.Body.String(), want) {
			t.Fatalf("GET %s 内容缺少 %q", path, want)
		}
	}

	// API 与静态资源共存于同一 handler。
	req := httptest.NewRequest(http.MethodGet, "/api/state", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("/api/state 响应异常：code=%d body=%s", rec.Code, rec.Body.String())
	}
}

// TestAPIStepLifecycle 在真实 handler 上跑一个完整单步-结束生命周期。
func TestAPIStepLifecycle(t *testing.T) {
	sess, err := NewSession("fn f() {\n  return 7;\n}\nprint(f());\n")
	if err != nil {
		t.Fatal(err)
	}
	h := sess.Handle()
	post := func(path string, body string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPost, path, strings.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}
	for i := 0; i < 50; i++ {
		rec := post("/api/step", `{"mode":"run"}`)
		if rec.Code != http.StatusOK {
			t.Fatalf("第 %d 次单步失败：%s", i, rec.Body.String())
		}
		if strings.Contains(rec.Body.String(), `"status":"terminated"`) {
			if !strings.Contains(rec.Body.String(), `"7"`) {
				t.Fatalf("输出应包含 7，实际 %s", rec.Body.String())
			}
			return
		}
	}
	t.Fatal("程序未能在限定步数内结束")
}
