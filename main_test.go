package main

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// httptest.NewRecorder 走完整 mux 但不绑定任何端口，可在禁止 socket 的环境中运行。
func TestRoutes(t *testing.T) {
	mux := newMux("web")

	cases := []struct {
		path       string
		wantStatus int
		wantSubstr string
	}{
		{"/", http.StatusOK, "<!doctype html>"},
		{"/styles.css", http.StatusOK, "--toolbar-h"},
		{"/js/viewport-engine.mjs", http.StatusOK, "computeScrollPlan"},
		{"/js/viewport-model.mjs", http.StatusOK, "ViewportModel"},
		{"/js/app-shell.mjs", http.StatusOK, "__viewportApp"},
		{"/static/styles.css", http.StatusOK, "--toolbar-h"},
		{"/api/health", http.StatusOK, `"status": "ok"`},
		{"/api/meta", http.StatusOK, "viewport-anchor-shell"},
		{"/does-not-exist", http.StatusNotFound, ""},
	}
	for _, tc := range cases {
		req := httptest.NewRequest(http.MethodGet, tc.path, nil)
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		if rec.Code != tc.wantStatus {
			t.Fatalf("%s: 状态码 = %d, 期望 %d", tc.path, rec.Code, tc.wantStatus)
		}
		if tc.wantSubstr != "" && !strings.Contains(rec.Body.String(), tc.wantSubstr) {
			t.Fatalf("%s: 响应缺少 %q", tc.path, tc.wantSubstr)
		}
	}
}

func TestHealthJSON(t *testing.T) {
	mux := newMux("web")
	req := httptest.NewRequest(http.MethodGet, "/api/health", nil)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	if ct := rec.Header().Get("Content-Type"); !strings.HasPrefix(ct, "application/json") {
		t.Fatalf("Content-Type = %q, 期望 application/json", ct)
	}
}
