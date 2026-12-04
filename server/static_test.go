package main

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// TestStaticFrontendServed 用 ResponseRecorder 验证前端资源可被服务、
// JS 模块带上正确 MIME，且 health 路由可用（不绑定真实端口）。
func TestStaticFrontendServed(t *testing.T) {
	mux := buildMux("../web")

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / 状态码 = %d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "死键布局编辑器") {
		t.Fatal("GET / 未返回 index.html 内容")
	}

	recJS := httptest.NewRecorder()
	mux.ServeHTTP(recJS, httptest.NewRequest(http.MethodGet, "/engine.mjs", nil))
	if recJS.Code != http.StatusOK {
		t.Fatalf("GET /engine.mjs 状态码 = %d", recJS.Code)
	}
	if ct := recJS.Header().Get("Content-Type"); !strings.Contains(ct, "text/javascript") {
		t.Fatalf("engine.mjs Content-Type = %q，期望 text/javascript", ct)
	}
	if !strings.Contains(recJS.Body.String(), "createSession") {
		t.Fatal("engine.mjs 内容异常")
	}

	recApp := httptest.NewRecorder()
	mux.ServeHTTP(recApp, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if recApp.Code != http.StatusOK || !strings.Contains(recApp.Body.String(), "onSave") {
		t.Fatalf("GET /app.js 异常：code=%d", recApp.Code)
	}

	recHealth := httptest.NewRecorder()
	mux.ServeHTTP(recHealth, httptest.NewRequest(http.MethodGet, "/api/health", nil))
	if recHealth.Code != http.StatusOK || !strings.Contains(recHealth.Body.String(), `"ok":true`) {
		t.Fatalf("GET /api/health 异常：code=%d body=%s", recHealth.Code, recHealth.Body.String())
	}
}
