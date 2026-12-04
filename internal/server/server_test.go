package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"gesturelab/internal/gesture"
)

func newTestHandler(t *testing.T) http.Handler {
	t.Helper()
	h, err := New(filepath.Join(t.TempDir(), "data"))
	if err != nil {
		t.Fatalf("New server: %v", err)
	}
	return h
}

func doJSON(t *testing.T, h http.Handler, method, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var rdr *bytes.Reader
	if body != nil {
		raw, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		rdr = bytes.NewReader(raw)
	} else {
		rdr = bytes.NewReader(nil)
	}
	req := httptest.NewRequest(method, target, rdr)
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestConfigGetPut(t *testing.T) {
	h := newTestHandler(t)

	rec := doJSON(t, h, "GET", "/api/config", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET config status=%d body=%s", rec.Code, rec.Body.String())
	}
	var cfg map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &cfg); err != nil {
		t.Fatal(err)
	}
	if cfg["threshold"].(float64) != 6 {
		t.Fatalf("默认 threshold = %v, want 6", cfg["threshold"])
	}

	rec = doJSON(t, h, "PUT", "/api/config", map[string]any{
		"threshold": 10, "pinchThreshold": 8, "tieBreak": "vertical", "allowSecondBeforeWin": true,
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("PUT config status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = doJSON(t, h, "GET", "/api/config", nil)
	var got map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &got)
	if got["threshold"].(float64) != 10 || got["pinchThreshold"].(float64) != 8 {
		t.Fatalf("配置未持久化: %v", got)
	}

	// 非法阈值被拒绝。
	rec = doJSON(t, h, "PUT", "/api/config", map[string]any{
		"threshold": 0, "tieBreak": "vertical",
	})
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("非法配置应 400, got %d", rec.Code)
	}
}

func TestScriptLibraryAndReplay(t *testing.T) {
	h := newTestHandler(t)

	rec := doJSON(t, h, "GET", "/api/scripts", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET scripts status=%d", rec.Code)
	}
	var list struct {
		Scripts []map[string]any `json:"scripts"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &list); err != nil {
		t.Fatal(err)
	}
	ids := map[string]bool{}
	for _, s := range list.Scripts {
		ids[s["id"].(string)] = true
	}
	for _, want := range []string{"normal-tie", "counterexample-after-win", "recovery-cancel", "pinch-before-win"} {
		if !ids[want] {
			t.Fatalf("内置脚本缺少 %s（现有 %v）", want, ids)
		}
	}

	// 按 ID 服务端重放 normal-tie。
	rec = doJSON(t, h, "POST", "/api/replay", map[string]any{"id": "normal-tie"})
	if rec.Code != http.StatusOK {
		t.Fatalf("replay status=%d body=%s", rec.Code, rec.Body.String())
	}
	var trace gesture.Trace
	if err := json.Unmarshal(rec.Body.Bytes(), &trace); err != nil {
		t.Fatal(err)
	}
	if trace.Winner != "sidebar-scroll" || trace.CancelCount != 1 {
		t.Fatalf("Go 重放 normal 结果错误: winner=%s cancels=%d", trace.Winner, trace.CancelCount)
	}
	if len(trace.Steps) != 4 {
		t.Fatalf("normal 脚本应有 4 步, got %d", len(trace.Steps))
	}

	// 提交一个用户脚本并再次列出/读取。
	userScript := map[string]any{
		"schema": 1, "name": "我的测试脚本",
		"config": map[string]any{"threshold": 6},
		"steps": []map[string]any{
			{"type": "pointerdown", "pointerId": 1, "x": 0, "y": 0, "zone": "canvas-card"},
			{"type": "pointermove", "pointerId": 1, "x": 7, "y": 0, "zone": "canvas-card"},
			{"type": "pointerup", "pointerId": 1, "x": 7, "y": 0, "zone": "canvas-card"},
		},
	}
	rec = doJSON(t, h, "POST", "/api/scripts", userScript)
	if rec.Code != http.StatusCreated {
		t.Fatalf("POST script status=%d body=%s", rec.Code, rec.Body.String())
	}
	var saved gesture.Script
	_ = json.Unmarshal(rec.Body.Bytes(), &saved)
	if !strings.HasPrefix(saved.ID, "u-") {
		t.Fatalf("用户脚本 ID 应自动生成 u- 前缀, got %q", saved.ID)
	}
	rec = doJSON(t, h, "GET", "/api/scripts/"+saved.ID, nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET user script status=%d", rec.Code)
	}
	rec = doJSON(t, h, "POST", "/api/replay", map[string]any{"id": saved.ID})
	if rec.Code != http.StatusOK {
		t.Fatalf("replay user script status=%d body=%s", rec.Code, rec.Body.String())
	}
	var userTrace gesture.Trace
	_ = json.Unmarshal(rec.Body.Bytes(), &userTrace)
	if userTrace.Winner != "card-drag" {
		t.Fatalf("用户脚本重放 winner=%s, want card-drag", userTrace.Winner)
	}
}

func TestStaticIndexServed(t *testing.T) {
	h := newTestHandler(t)
	req := httptest.NewRequest("GET", "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / status=%d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "手势仲裁") {
		t.Fatal("首页内容不符合预期（缺少应用标题）")
	}
}
